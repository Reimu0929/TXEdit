#include "config.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <fcntl.h>
#include <stdexcept>
#include <sys/file.h>
#include <unistd.h>
#ifdef TXEDIT_FREETYPE
#include <ft2build.h>
#include FT_FREETYPE_H
#endif

namespace {
bool same(Shortcut a, Shortcut b) {
    return a.key == b.key && a.mod == b.mod;
}

size_t index(Command command) { return static_cast<size_t>(command); }

bool active(Command command, bool terminal) {
    return !terminal || (command != Command::Font && command != Command::VT);
}

std::filesystem::path xdg_path(const char* var, const char* prefix) {
    if (const auto* value = std::getenv(var); value && *value)
        return std::filesystem::path(value) / "txedit";
    if (const auto* home = std::getenv("HOME"); home && *home)
        return std::filesystem::path(home) / prefix / "txedit";
    throw std::runtime_error(std::string("Set ") + var + " or HOME");
}
}

std::filesystem::path config_path() { return xdg_path("XDG_CONFIG_HOME", ".config") / "config.ini"; }
std::filesystem::path state_directory() { return xdg_path("XDG_STATE_HOME", ".local/state"); }

Config::Config() : path_(config_path()), version_(file_version(path_)) {
    if (version_.exists) {
        const auto contents = read_text(path_);
        if (!g_key_file_load_from_data(keys_.get(), contents.data(), contents.size(),
                static_cast<GKeyFileFlags>(G_KEY_FILE_KEEP_COMMENTS | G_KEY_FILE_KEEP_TRANSLATIONS), nullptr))
            throw std::runtime_error("Cannot read config.ini");
        if (!(file_version(path_) == version_)) throw std::runtime_error("config.ini changed while reading");
    }
}

std::optional<std::string> Config::get(const char* group, const char* key) const {
    const std::unique_ptr<gchar, decltype(&g_free)> value(
        g_key_file_get_string(keys_.get(), group, key, nullptr), g_free);
    if (!value) return std::nullopt;
    return std::string(value.get());
}

void Config::set(const char* group, const char* key, const std::string& value) {
    g_key_file_set_string(keys_.get(), group, key, value.c_str());
}

void Config::save() {
    std::filesystem::create_directories(path_.parent_path());
    struct Lock {
        int fd;
        ~Lock() { if (fd >= 0) close(fd); }
    } lock{open((path_.parent_path() / ".config.lock").c_str(),
                O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600)};
    if (lock.fd < 0 || flock(lock.fd, LOCK_EX) < 0)
        throw std::runtime_error("Cannot lock config.ini");
    if (!(file_version(path_) == version_))
        throw std::runtime_error("config.ini changed. Reopen settings before saving.");
    gsize size = 0;
    const std::unique_ptr<gchar, decltype(&g_free)> data(
        g_key_file_to_data(keys_.get(), &size, nullptr), g_free);
    version_ = save_document({path_, std::string(data.get(), size), 0, 0, 0, 0, 0, version_});
}

std::optional<int> setting_integer(std::string_view value, int min, int max) {
    if (value.empty()) return std::nullopt;
    int number = 0;
    const auto result = std::from_chars(value.data(), value.data() + value.size(), number);
    if (result.ec != std::errc{} || result.ptr != value.data() + value.size() ||
        number < min || number > max) return std::nullopt;
    return number;
}

bool valid_api_url(const std::string& url) {
    const std::unique_ptr<GUri, decltype(&g_uri_unref)> uri(
        g_uri_parse(url.c_str(), G_URI_FLAGS_NONE, nullptr), g_uri_unref);
    return uri && g_uri_get_host(uri.get()) && *g_uri_get_host(uri.get()) &&
        (url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0) &&
        !g_uri_get_userinfo(uri.get()) && !g_uri_get_query(uri.get()) &&
        !g_uri_get_fragment(uri.get()) && url.find_first_of(" \t\r\n") == std::string::npos;
}

bool valid_env_name(std::string_view name) {
    return !name.empty() && !g_ascii_isdigit(name.front()) &&
        name.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") == std::string::npos;
}

int legacy_font_size() {
    const auto path = state_directory() / "state.ini";
    const std::unique_ptr<GKeyFile, decltype(&g_key_file_free)> state(g_key_file_new(), g_key_file_free);
    if (g_key_file_load_from_file(state.get(), path.c_str(), G_KEY_FILE_NONE, nullptr)) {
        const int value = g_key_file_get_integer(state.get(), "view", "font_size", nullptr);
        if (value >= 16 && value <= 40) return value;
    }
    return 24;
}

void check_font(const std::string& path, int pixels) {
#ifdef TXEDIT_FREETYPE
    if (!std::filesystem::is_regular_file(path))
        throw std::runtime_error("Cannot load font: " + path);
    struct Font {
        FT_Library library = nullptr;
        FT_Face face = nullptr;
        ~Font() {
            if (face) FT_Done_Face(face);
            if (library) FT_Done_FreeType(library);
        }
    } font;
    if (FT_Init_FreeType(&font.library) || FT_New_Face(font.library, path.c_str(), 0, &font.face) ||
        FT_Set_Pixel_Sizes(font.face, 0, pixels))
        throw std::runtime_error("Cannot load font: " + path);
#else
    (void)path;
    (void)pixels;
#endif
}

const std::array<CommandInfo, static_cast<size_t>(Command::Count)>& commands() {
    static const std::array<CommandInfo, static_cast<size_t>(Command::Count)> values{{
        {"help", "Help", {{SDLK_F1}}},
        {"files", "Files", {{SDLK_F2}}},
        {"save", "Save", {{SDLK_F3}, {SDLK_s, KMOD_CTRL}}},
        {"save_as", "Save as", {{SDLK_s, KMOD_CTRL | KMOD_SHIFT}}},
        {"find", "Find", {{SDLK_F5}, {SDLK_f, KMOD_CTRL}}},
        {"find_next", "Find next", {{SDLK_g, KMOD_CTRL}}},
        {"replace", "Replace", {{SDLK_F6}}},
        {"copy", "Copy", {{SDLK_c, KMOD_CTRL}}},
        {"cut", "Cut", {{SDLK_x, KMOD_CTRL}}},
        {"paste", "Paste", {{SDLK_v, KMOD_CTRL}}},
        {"select_all", "Select all", {{SDLK_a, KMOD_CTRL}}},
        {"undo", "Undo", {{SDLK_z, KMOD_CTRL}}},
        {"redo", "Redo", {{SDLK_y, KMOD_CTRL}, {SDLK_z, KMOD_CTRL | KMOD_SHIFT}}},
        {"font", "Font size", {{SDLK_F7}}},
        {"ai", "AI chat", {{SDLK_F8}}},
        {"vt", "Switch VT", {{SDLK_F11}}},
        {"quit", "Exit", {{SDLK_F12}, {SDLK_q, KMOD_CTRL}}},
    }};
    return values;
}

const std::vector<Shortcut>& shortcut_choices() {
    static const auto choices = [] {
        std::vector<Shortcut> values;
        for (const auto key : {SDLK_F1, SDLK_F2, SDLK_F3, SDLK_F5, SDLK_F6, SDLK_F8, SDLK_F11, SDLK_F12})
            values.push_back({key});
        for (SDL_Keycode key = SDLK_a; key <= SDLK_z; ++key) {
            if (std::string_view("hijkmt").find(static_cast<char>(key)) == std::string_view::npos)
                values.push_back({key, KMOD_CTRL});
            if (std::string_view("ckt").find(static_cast<char>(key)) == std::string_view::npos)
                values.push_back({key, KMOD_CTRL | KMOD_SHIFT});
        }
        return values;
    }();
    return choices;
}

std::string shortcut_name(Shortcut shortcut) {
    std::string value;
    if (shortcut.mod & KMOD_CTRL) value += "Ctrl+";
    if (shortcut.mod & KMOD_SHIFT) value += "Shift+";
    return value + SDL_GetKeyName(shortcut.key);
}

Bindings::Bindings(const Config* config) {
    if (!config) return;
    for (size_t i = 0; i < commands().size(); ++i) {
        const auto value = config->get("keys", commands()[i].id);
        if (!value || value->empty()) continue;
        const auto& choices = shortcut_choices();
        const auto found = std::find_if(choices.begin(), choices.end(), [&](auto key) {
            return shortcut_name(key) == *value;
        });
        if (found == choices.end())
            throw std::runtime_error(std::string("Invalid shortcut for ") + commands()[i].label);
        overrides_[i] = *found;
    }
}

void Bindings::set(Command command, std::optional<Shortcut> value) { overrides_[index(command)] = value; }
std::optional<Shortcut> Bindings::custom(Command command) const { return overrides_[index(command)]; }

std::vector<Shortcut> Bindings::effective(Command command, bool terminal, bool terminal_input) const {
    if (!active(command, terminal)) return {};
    const auto custom_key = custom(command);
    if (custom_key && !(terminal_input && (custom_key->mod & KMOD_SHIFT))) return {*custom_key};
    auto values = commands()[index(command)].defaults;
    if (command == Command::SaveAs && terminal_input) return {{SDLK_F4}};
    if (terminal_input)
        values.erase(std::remove_if(values.begin(), values.end(), [](auto key) {
            return key.mod & KMOD_SHIFT;
        }), values.end());
    return values;
}

std::string Bindings::conflict() const {
    for (const bool terminal_input : {false, true}) {
        for (size_t i = 0; i < commands().size(); ++i) {
            for (const auto key : effective(static_cast<Command>(i), false, terminal_input)) {
                for (size_t j = i + 1; j < commands().size(); ++j) {
                    const auto other = effective(static_cast<Command>(j), false, terminal_input);
                    if (std::any_of(other.begin(), other.end(), [&](auto value) { return same(key, value); }))
                        return shortcut_name(key) + " is assigned to " + commands()[i].label +
                            " and " + commands()[j].label;
                }
            }
        }
    }
    return {};
}

std::optional<Command> Bindings::match(const SDL_Keysym& key, bool terminal, bool terminal_input) const {
    Uint16 mod = KMOD_NONE;
    if (key.mod & KMOD_CTRL) mod |= KMOD_CTRL;
    if (key.mod & KMOD_SHIFT) mod |= KMOD_SHIFT;
    if (key.mod & (KMOD_ALT | KMOD_GUI)) return std::nullopt;
    if (!(mod & KMOD_CTRL) && (key.sym < SDLK_F1 || key.sym > SDLK_F12))
        return std::nullopt;
    for (size_t i = 0; i < commands().size(); ++i) {
        const auto command = static_cast<Command>(i);
        for (const auto value : effective(command, terminal, terminal_input))
            if (same(value, {key.sym, mod})) return command;
    }
    return std::nullopt;
}

std::string Bindings::label(Command command, bool terminal, bool terminal_input, bool all) const {
    std::string value;
    for (const auto key : effective(command, terminal, terminal_input)) {
        if (!value.empty()) value += "/";
        value += shortcut_name(key);
        if (!all) break;
    }
    return value;
}

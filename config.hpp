#pragma once

#include "storage.hpp"

#include <SDL.h>
#include <glib.h>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

std::filesystem::path config_path();
std::filesystem::path state_directory();
inline constexpr auto default_font = "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc";

class Config {
public:
    Config();
    std::optional<std::string> get(const char* group, const char* key) const;
    void set(const char* group, const char* key, const std::string& value);
    void save();

private:
    std::filesystem::path path_;
    FileVersion version_;
    std::unique_ptr<GKeyFile, decltype(&g_key_file_free)> keys_{g_key_file_new(), g_key_file_free};
};

std::optional<int> setting_integer(std::string_view value, int min, int max);
bool valid_api_url(const std::string& url);
bool valid_env_name(std::string_view name);
int legacy_font_size();
void check_font(const std::string& path, int pixels);

enum class Command {
    Help, Files, Save, SaveAs, Find, FindNext, Replace, Copy, Cut, Paste, SelectAll,
    Undo, Redo, Font, AI, VT, Quit, Count
};

struct Shortcut {
    SDL_Keycode key;
    Uint16 mod = KMOD_NONE;
};

struct CommandInfo {
    const char* id;
    const char* label;
    std::vector<Shortcut> defaults;
};

const std::array<CommandInfo, static_cast<size_t>(Command::Count)>& commands();
const std::vector<Shortcut>& shortcut_choices();
std::string shortcut_name(Shortcut shortcut);

class Bindings {
public:
    explicit Bindings(const Config* config = nullptr);
    void set(Command command, std::optional<Shortcut> value);
    std::optional<Shortcut> custom(Command command) const;
    std::string conflict() const;
    std::optional<Command> match(const SDL_Keysym& key, bool terminal, bool terminal_input) const;
    std::string label(Command command, bool terminal, bool terminal_input, bool all = false) const;

private:
    std::vector<Shortcut> effective(Command command, bool terminal, bool terminal_input) const;
    std::array<std::optional<Shortcut>, static_cast<size_t>(Command::Count)> overrides_{};
};

int run_config();

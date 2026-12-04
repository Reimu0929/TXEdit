#include "config.hpp"
#include "terminal.hpp"

#include <algorithm>
#include <cwchar>
#include <ncurses.h>
#include <stdexcept>
#include <utility>
#include <unistd.h>

namespace {
enum class Kind { Text, Multiline, Toggle, Layout, Shortcut };

struct Field {
    const char* group;
    const char* key;
    const char* label;
    std::string value;
    Kind kind = Kind::Text;
    Command command = Command::Count;
    bool dirty = false;
};

std::wstring from_utf8(const std::string& text) {
    std::wstring value;
    for (auto* p = text.c_str(); *p; p = g_utf8_next_char(p))
        value.push_back(static_cast<wchar_t>(g_utf8_get_char(p)));
    return value;
}

std::string to_utf8(std::wstring_view text) {
    std::string value;
    for (auto ch : text) {
        char bytes[6];
        value.append(bytes, g_unichar_to_utf8(ch, bytes));
    }
    return value;
}

struct Input {
    wint_t value = 0;
    int status = ERR;
    bool special(int key) const { return status == KEY_CODE_YES && value == static_cast<wint_t>(key); }
    bool character(wint_t ch) const { return status == OK && value == ch; }
    bool enter() const { return special(KEY_ENTER) || character('\n') || character('\r'); }
};

Input read_input() {
    Input input;
    input.status = get_wch(&input.value);
    return input;
}

class ConfigScreen {
public:
    ConfigScreen();
    int run();

private:
    void draw();
    void change(Field& field, std::string value);
    void edit(Field& field);
    std::optional<size_t> choose(const std::vector<std::string>& choices, size_t current,
                                 std::string_view heading, bool discard = false);
    void save();
    void validate(size_t row) const;
    [[maybe_unused]] size_t find(const char* group, const char* key) const;
    std::string display_value(const Field& field) const;

    Config config_;
    TerminalDisplay screen_;
    std::vector<Field> fields_;
    size_t selected_ = 0;
    size_t first_ = 0;
    std::string status_;
};

ConfigScreen::ConfigScreen() {
    const auto add = [&](const char* group, const char* key, const char* label, std::string fallback,
                         Kind kind = Kind::Text, Command command = Command::Count) {
        auto value = config_.get(group, key);
        fields_.push_back({group, key, label, value ? *value : std::move(fallback), kind, command});
    };
#ifdef TXEDIT_AI
    add("ai", "enabled", "Enabled", "false", Kind::Toggle);
    add("ai", "base_url", "Base URL", "");
    add("ai", "model", "Model", "");
    add("ai", "api_key_env", "API key variable", "TXEDIT_API_KEY");
    add("ai", "timeout", "Timeout (seconds)", "120");
    add("ai", "system_prompt", "System prompt", "", Kind::Multiline);
#endif
#ifdef TXEDIT_FREETYPE
    add("view", "font_path", "Font file", "");
    add("view", "font_size", "Font size (px)", std::to_string(legacy_font_size()));
#endif
    add("input", "ime", "IME", "true", Kind::Toggle);
    add("input", "layout", "Keyboard layout", "default", Kind::Layout);
    add("input", "sysctrl_vt", "SysCtrl VT (0 = auto)", "0");
    for (size_t i = 0; i < commands().size(); ++i) {
        add("keys", commands()[i].id, commands()[i].label, "", Kind::Shortcut, static_cast<Command>(i));
    }
}

std::string ConfigScreen::display_value(const Field& field) const {
    if (field.kind == Kind::Shortcut && field.value.empty()) {
        const Bindings defaults;
        auto value = defaults.label(field.command, false, false, true);
        if (field.command == Command::SaveAs) value += " (F4 in terminal)";
        return value + " (default)";
    }
    if (std::string_view(field.key) == "font_path" && field.value.empty()) return "(default)";
    if (field.kind == Kind::Multiline && field.value.find('\n') != std::string::npos)
        return field.value.substr(0, field.value.find('\n')) + " ...";
    return field.value;
}

void ConfigScreen::draw() {
    screen_.begin();
    screen_.text(1, 0, "TXEdit Settings");
    const int rows = std::max(1, screen_.height() - 4);
    const int value_column = std::min(31, std::max(1, screen_.width() / 2));
    const int label_column = value_column > 22 ? 8 : 1;
    if (selected_ < first_) first_ = selected_;
    if (selected_ - first_ >= static_cast<size_t>(rows)) first_ = selected_ - rows + 1;
    for (int row = 0; row < rows && first_ + row < fields_.size(); ++row) {
        const size_t index = first_ + row;
        const auto& field = fields_[index];
        if (index == selected_) screen_.rectangle({0, row + 1, screen_.width(), 1});
        const auto group = std::string_view(field.group);
        const auto category = group == "ai" ? "API" : group == "view" ? "Font" :
            group == "input" ? "Input" : "Keys";
        const SDL_Rect label_area{0, row + 1, value_column - 1, 1};
        screen_.clip(&label_area);
        if (label_column > 1) screen_.text(1, row + 1, category);
        screen_.text(label_column, row + 1, field.label);
        screen_.clip(nullptr);
        screen_.text(value_column, row + 1, display_value(field));
    }
    screen_.text(1, screen_.height() - 3, status_);
    screen_.text(1, screen_.height() - 2, "Up/Down Select   Enter Edit   F2 Save   Esc Exit");
    screen_.present();
}

void ConfigScreen::change(Field& field, std::string value) {
    if (field.value == value) return;
    field.value = std::move(value);
    field.dirty = true;
    status_ = "Unsaved changes";
}

std::optional<size_t> ConfigScreen::choose(const std::vector<std::string>& choices, size_t current,
                                           std::string_view heading, bool discard) {
    size_t first = 0;
    for (;;) {
        screen_.begin();
        screen_.text(1, 0, heading);
        const auto rows = static_cast<size_t>(std::max(1, screen_.height() - 3));
        if (current < first) first = current;
        if (current - first >= rows) first = current - rows + 1;
        for (size_t i = first; i < choices.size() && i - first < rows; ++i) {
            const int row = static_cast<int>(i - first) + 1;
            if (i == current) screen_.rectangle({0, row, screen_.width(), 1});
            screen_.text(1, row, choices[i]);
        }
        screen_.text(1, screen_.height() - 1,
                     discard ? "Enter Confirm   Esc Keep editing" : "Up/Down Select   Enter Apply   Esc Back");
        screen_.present();
        const auto input = read_input();
        if (input.character(27)) return std::nullopt;
        if (input.enter()) return current;
        if (input.special(KEY_UP) && current > 0) --current;
        if (input.special(KEY_DOWN) && current + 1 < choices.size()) ++current;
    }
}

void ConfigScreen::edit(Field& field) {
    if (field.kind == Kind::Toggle) {
        change(field, field.value == "true" ? "false" : "true");
        return;
    }
    if (field.kind == Kind::Layout || field.kind == Kind::Shortcut) {
        std::vector<std::string> choices;
        if (field.kind == Kind::Layout) choices = {"default", "jis", "us"};
        else {
            choices.emplace_back("Default");
            for (const auto shortcut : shortcut_choices()) choices.push_back(shortcut_name(shortcut));
        }
        const auto found = std::find(choices.begin(), choices.end(), field.value);
        const size_t current = found == choices.end() ? 0 : found - choices.begin();
        if (const auto selected = choose(choices, current, field.label))
            change(field, field.kind == Kind::Shortcut && *selected == 0 ? "" : choices[*selected]);
        return;
    }

    const bool multiline = field.kind == Kind::Multiline;
    auto value = from_utf8(field.value);
    size_t cursor = value.size();
    size_t top = 0;
    size_t left = 0;
    for (;;) {
        screen_.begin();
        screen_.text(1, 0, field.label);
        std::vector<std::wstring_view> lines;
        std::wstring_view remaining(value);
        while (true) {
            const auto end = remaining.find(L'\n');
            lines.push_back(remaining.substr(0, end));
            if (end == std::wstring_view::npos) break;
            remaining.remove_prefix(end + 1);
        }
        size_t line = 0;
        size_t start = 0;
        while (line + 1 < lines.size() && cursor > start + lines[line].size()) {
            start += lines[line].size() + 1;
            ++line;
        }
        const size_t column = cursor - start;
        const auto rows = static_cast<size_t>(std::max(1, screen_.height() - 4));
        if (line < top) top = line;
        if (line - top >= rows) top = line - rows + 1;
        left = std::min(left, column);
        const auto width = [&](size_t from) {
            int cells = 0;
            for (size_t at = from; at < column; ++at) cells += std::max(0, wcwidth(lines[line][at]));
            return cells;
        };
        int cells = width(left);
        while (cells >= std::max(1, screen_.width() - 2) && left < column)
            cells -= std::max(0, wcwidth(lines[line][left++]));
        for (size_t row = 0; row < rows && top + row < lines.size(); ++row) {
            const auto visible = lines[top + row];
            screen_.text(1, static_cast<int>(row) + 2, to_utf8(visible.substr(std::min(left, visible.size()))));
        }
        screen_.caret(1 + cells, static_cast<int>(line - top) + 2);
        screen_.text(1, screen_.height() - 1,
                     multiline ? "Enter New line   F2 Apply   Esc Back" : "Enter Apply   Esc Back");
        screen_.present();
        const auto input = read_input();
        if (input.character(27)) return;
        if ((multiline && input.special(KEY_F(2))) || (!multiline && input.enter())) {
            change(field, to_utf8(value));
            return;
        }
        if (input.special(KEY_LEFT) && cursor > 0) --cursor;
        else if (input.special(KEY_RIGHT) && cursor < value.size()) ++cursor;
        else if (input.special(KEY_HOME)) cursor = start;
        else if (input.special(KEY_END)) cursor = start + lines[line].size();
        else if (input.special(KEY_UP) && line > 0)
            cursor = start - lines[line - 1].size() - 1 + std::min(column, lines[line - 1].size());
        else if (input.special(KEY_DOWN) && line + 1 < lines.size())
            cursor = start + lines[line].size() + 1 + std::min(column, lines[line + 1].size());
        else if ((input.special(KEY_BACKSPACE) || input.character(127) || input.character(8)) && cursor > 0)
            value.erase(--cursor, 1);
        else if (input.special(KEY_DC) && cursor < value.size()) value.erase(cursor, 1);
        else if (input.character(21)) {
            value.erase(start, column);
            cursor = start;
        } else if (multiline && input.enter()) value.insert(cursor++, 1, L'\n');
        else if (input.status == OK && g_unichar_validate(input.value) && !g_unichar_iscntrl(input.value))
            value.insert(cursor++, 1, static_cast<wchar_t>(input.value));
    }
}

size_t ConfigScreen::find(const char* group, const char* key) const {
    return std::find_if(fields_.begin(), fields_.end(), [&](const auto& field) {
        return std::string_view(field.group) == group && std::string_view(field.key) == key;
    }) - fields_.begin();
}

void ConfigScreen::validate(size_t row) const {
    const auto& f = fields_[row];
    const auto key = std::string_view(f.key);
#ifdef TXEDIT_AI
    if (std::string_view(f.group) == "ai") {
        const bool enabled = fields_[find("ai", "enabled")].value == "true";
        if (key == "base_url" && (enabled || !f.value.empty()) && !valid_api_url(f.value))
            throw std::runtime_error("Enter an HTTP(S) base URL without credentials, query or fragment");
        if (key == "model" && enabled && f.value.find_first_not_of(" \t") == std::string::npos)
            throw std::runtime_error("Enter a model name");
        if (key == "api_key_env" && !f.value.empty() && !valid_env_name(f.value))
            throw std::runtime_error("Enter a valid environment variable name");
        if (key == "timeout" && !f.value.empty() && !setting_integer(f.value, 1, 600))
            throw std::runtime_error("Enter a timeout from 1 to 600 seconds");
    }
#endif
    if (f.kind == Kind::Toggle && f.value != "true" && f.value != "false")
        throw std::runtime_error("Choose true or false");
    if (f.kind == Kind::Layout && f.value != "default" && f.value != "jis" && f.value != "us")
        throw std::runtime_error("Choose default, jis, or us");
    if (key == "font_size" && !setting_integer(f.value, 16, 40))
        throw std::runtime_error("Enter a font size from 16 to 40");
    if (key == "sysctrl_vt" && !setting_integer(f.value, 0, 12))
        throw std::runtime_error("Enter 0 for auto, or a VT from 1 to 12");
}

void ConfigScreen::save() {
    if (std::none_of(fields_.begin(), fields_.end(), [](const auto& f) { return f.dirty; })) {
        status_ = "No changes to save";
        return;
    }
    const auto group_dirty = [&](std::string_view group) {
        return std::any_of(fields_.begin(), fields_.end(), [&](const auto& field) {
            return field.dirty && group == field.group;
        });
    };
    const bool ai_dirty = group_dirty("ai");
    for (size_t i = 0; i < fields_.size(); ++i) {
        const auto& field = fields_[i];
        if (!field.dirty && !(ai_dirty && std::string_view(field.group) == "ai")) continue;
        try {
            validate(i);
        } catch (...) {
            selected_ = i;
            throw;
        }
    }
#ifdef TXEDIT_FREETYPE
    const size_t path_row = find("view", "font_path");
    const auto& path = fields_[path_row];
    const auto& size = fields_[find("view", "font_size")];
    if (!path.value.empty() && (path.dirty || size.dirty)) {
        try {
            if (!std::filesystem::path(path.value).is_absolute())
                throw std::runtime_error("Enter an absolute font path");
            check_font(path.value, setting_integer(size.value, 16, 40).value_or(24));
        } catch (...) {
            selected_ = path_row;
            throw;
        }
    }
#endif
    if (group_dirty("keys")) {
        Bindings bindings;
        for (size_t i = 0; i < fields_.size(); ++i) {
            const auto& field = fields_[i];
            if (field.kind != Kind::Shortcut || field.value.empty()) continue;
            const auto& choices = shortcut_choices();
            const auto match = std::find_if(choices.begin(), choices.end(), [&](auto shortcut) {
                return shortcut_name(shortcut) == field.value;
            });
            if (match == choices.end()) {
                selected_ = i;
                throw std::runtime_error("Choose a supported shortcut");
            }
            bindings.set(field.command, *match);
        }
        if (const auto message = bindings.conflict(); !message.empty())
            throw std::runtime_error(message);
    }
    for (const auto& field : fields_)
        if (field.dirty) config_.set(field.group, field.key, field.value);
    config_.save();
    for (auto& field : fields_) field.dirty = false;
    status_ = "Saved. Restart TXEdit to apply changes.";
}

int ConfigScreen::run() {
    for (;;) {
        draw();
        const auto input = read_input();
        if (input.character(27)) {
            if (std::none_of(fields_.begin(), fields_.end(), [](const auto& f) { return f.dirty; })) return 0;
            const auto decision = choose({"Keep editing", "Discard changes"}, 0, "Exit TXEdit Settings?", true);
            if (decision == 1) return 0;
        } else if (input.special(KEY_UP) && selected_ > 0) --selected_;
        else if (input.special(KEY_DOWN) && selected_ + 1 < fields_.size()) ++selected_;
        else if (input.enter()) edit(fields_[selected_]);
        else if (input.special(KEY_F(2))) {
            try {
                save();
            } catch (const std::exception& error) {
                status_ = error.what();
            }
        }
    }
}
}

int run_config() {
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
        throw std::runtime_error("--config requires an interactive terminal");
    return ConfigScreen().run();
}

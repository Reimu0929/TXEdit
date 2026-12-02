#include "display.hpp"
#include "document.hpp"
#include "fcitx.hpp"
#include "ime.hpp"
#include "setup.hpp"
#include "storage.hpp"
#include "sleep.hpp"
#ifdef TXEDIT_AI
#include "chat.hpp"
#endif

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <linux/vt.h>
#include <unistd.h>

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

namespace {
constexpr SDL_Color ink{230, 234, 239, 255};
constexpr SDL_Color muted{172, 185, 202, 255};
constexpr SDL_Color accent{151, 220, 191, 255};
constexpr SDL_Color panel{34, 42, 53, 255};
constexpr SDL_Color highlight{50, 79, 94, 255};


struct Options {
    bool cpu = false;
    bool smoke = false;
    bool desktop = false;
    bool terminal = false;
    bool rgb565 = false;
    bool probe = false;
    bool ime = true;
    bool jis = false;
    bool console_jis = true;
    int pixels = 24;
    int sysctrl_vt = 0;
    fs::path path;
    std::string font = "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc";
};

struct SaveResult {
    Snapshot snapshot;
    std::optional<FileVersion> version;
    std::string error;
    bool recovery;
};

std::string key_text(const SDL_Keysym& key, bool jis) {
    const auto symbol = key.sym;
    if (key.mod & (KMOD_CTRL | KMOD_ALT | KMOD_GUI)) return {};
    const bool shift = key.mod & KMOD_SHIFT;
    if (jis) {
        switch (key.scancode) {
        case SDL_SCANCODE_2: return shift ? "\"" : "2";
        case SDL_SCANCODE_6: return shift ? "&" : "6";
        case SDL_SCANCODE_7: return shift ? "'" : "7";
        case SDL_SCANCODE_8: return shift ? "(" : "8";
        case SDL_SCANCODE_9: return shift ? ")" : "9";
        case SDL_SCANCODE_0: return shift ? "" : "0";
        case SDL_SCANCODE_MINUS: return shift ? "=" : "-";
        case SDL_SCANCODE_EQUALS: return shift ? "~" : "^";
        case SDL_SCANCODE_LEFTBRACKET: return shift ? "`" : "@";
        case SDL_SCANCODE_RIGHTBRACKET: return shift ? "{" : "[";
        case SDL_SCANCODE_BACKSLASH: return shift ? "}" : "]";
        case SDL_SCANCODE_SEMICOLON: return shift ? "+" : ";";
        case SDL_SCANCODE_APOSTROPHE: return shift ? "*" : ":";
        case SDL_SCANCODE_INTERNATIONAL1: return shift ? "_" : "\\";
        case SDL_SCANCODE_INTERNATIONAL3: return shift ? "|" : "\\";
        case SDL_SCANCODE_GRAVE: return {};
        default: break;
        }
    }
    if (symbol < 32 || symbol > 126) return {};
    char code = static_cast<char>(symbol);
    if (code >= 'a' && code <= 'z') {
        if (shift != bool(key.mod & KMOD_CAPS)) code += 'A' - 'a';
    } else if (shift) {
        const std::string_view plain = "`1234567890-=[]\\;',./";
        const std::string_view shifted = "~!@#$%^&*()_+{}|:\"<>?";
        const auto index = plain.find(code);
        if (index != std::string_view::npos) code = shifted[index];
    }
    return std::string(1, code);
}

fs::path state_directory() {
    if (const auto* state = std::getenv("XDG_STATE_HOME"); state && *state)
        return fs::path(state) / "txedit";
    if (const auto* home = std::getenv("HOME"); home && *home)
        return fs::path(home) / ".local/state/txedit";
    throw std::runtime_error("Set XDG_STATE_HOME or HOME");
}

bool is_document(const fs::path& path) {
    return path.extension() == ".txt" || path.extension() == ".md";
}

class App {
public:
    explicit App(Options options) : options_(std::move(options)) {}
    int run();

private:
    void open_document(const fs::path& path);
    void render();
    void render_browser(int y, int bottom);
    void key(const SDL_KeyboardEvent& event, const std::string& console_text = {});
    void edit_key(const SDL_KeyboardEvent& event, const std::string& typed);
    void browser_key(const SDL_Keysym& key);
    void insert(const std::string& text);
    void prompt(std::string label, std::function<void(std::string)> handler,
                std::string initial = {});
    void confirm(const std::string& label, std::function<void()> handler);
    void leave_document(const std::function<void()>& handler);
    void search(size_t from);
    void save(const fs::path& path);
    void enqueue(bool recovery, fs::path path, FileVersion version);
    void complete_save();
    void clear_recovery();
    void load_preferences();
    void save_preferences();
    void restore(Snapshot snapshot);
    void start_display();
    void pause_display();
    void resume_display();
    void sleep_changed(bool sleeping);
    void prepare_sleep();
    void browse(const fs::path& directory);
    fs::path working_directory() const;
    int editor_width() const;
    int margin() const { return options_.terminal ? 1 : 14; }
#ifdef TXEDIT_AI
    void toggle_chat();
    void render_chat(int y, int bottom);
    bool chat_key(SDL_Keycode symbol, bool ctrl, bool shift);
    std::unique_ptr<Chat> chat_;
    bool chat_visible_ = false;
    bool review_attachment_ = false;
    std::string attachment_;
    size_t chat_top_ = 0;
#endif
    size_t line_for(size_t position) const;
    std::string line(size_t index) const;
    size_t rows() const;
    void move_cursor(size_t destination, bool select);
    void update_view();

    Options options_;
    Document document_;
    fs::path path_;
    FileVersion version_;
    unsigned long long id_ = 1;
    bool restored_ = false;
    size_t top_ = 0;
    int horizontal_ = 0;
    std::unique_ptr<EditorDisplay> display_;
    std::unique_ptr<Ime> ime_;
    std::unique_ptr<SleepMonitor> sleep_;
    bool sleeping_ = false;
    bool prepare_pending_ = false;
    bool sleep_save_started_ = false;
    fs::path recovery_;
    int lock_ = -1;
    std::future<SaveResult> job_;
    unsigned long long recovered_generation_ = std::numeric_limits<unsigned long long>::max();
    Clock::time_point next_recovery_ = Clock::now() + 5s;
    Clock::time_point resume_at_{};
    Clock::time_point next_resume_retry_{};
    int vt_ = 0;
    bool left_vt_ = false;
    bool running_ = true;
    bool redraw_ = true;
    bool keep_cursor_visible_ = true;
    bool scanout_reported_ = false;
    bool first_frame_ = true;
    Clock::time_point input_at_{};
    std::string message_;
    Clock::time_point message_until_{};
    void show_message(std::string text);
    std::string clipboard_;
    std::string query_;
    std::string prompt_label_;
    std::string prompt_text_;
    std::function<void(std::string)> on_prompt_;
    std::function<void()> on_confirm_;
    std::string confirmation_message_;
    bool browser_ = false;
    bool sort_by_time_ = false;
    fs::path directory_;
    std::vector<fs::directory_entry> entries_;
    std::deque<fs::path> recent_;
    bool show_recent_ = false;
    size_t selected_ = 0;
    size_t browser_top_ = 0;
    bool dirty() const { return restored_ || document_.dirty(); }
};

size_t App::line_for(size_t position) const {
    const auto& lines = document_.lines();
    return std::upper_bound(lines.begin(), lines.end(), position) - lines.begin() - 1;
}

std::string App::line(size_t index) const {
    const auto& lines = document_.lines();
    const auto start = lines.at(index);
    const auto end = index + 1 < lines.size() ? lines[index + 1] - 1 : document_.size();
    return document_.slice(start, end - start);
}

size_t App::rows() const {
    return std::max(1, display_->height() / display_->line_height() - 4);
}

int App::editor_width() const {
#ifdef TXEDIT_AI
    if (chat_visible_ && !browser_) return display_->width() * 3 / 5;
#endif
    return display_->width();
}

void App::update_view() {
    if (!keep_cursor_visible_) return;
    keep_cursor_visible_ = false;
    const auto current = line_for(document_.cursor);
    if (current < top_) top_ = current;
    if (current >= top_ + rows()) top_ = current - rows() + 1;
    const auto& offsets = document_.lines();
    const auto x = display_->measure(line(current).substr(0, document_.cursor - offsets[current]));
    if (x < horizontal_) horizontal_ = x;
    const auto available = std::max(1, editor_width() - 2 * margin());
    const int padding = options_.terminal ? 1 : 4;
    if (x > horizontal_ + available - padding) horizontal_ = std::max(0, x - available + 2 * padding);
}

void App::render() {
    auto& screen = *display_;
    screen.begin();
    const auto height = screen.line_height();
    const auto width = screen.width();
    screen.rectangle(0, 0, width, height, panel);
    const auto folder = working_directory().string();
    const auto title = browser_ ? (show_recent_ ? "Recent documents | " + folder : folder) :
        (path_.empty() ? "Untitled" : path_.filename().string()) + (dirty() ? " *" : "") + " | " + folder;
    if (options_.rgb565 || ime_) {
        const auto* indicator = ime_ ? ime_->input_indicator() : "A";
        const auto badge_x = width - margin() - screen.measure(indicator);
        const SDL_Rect title_area{0, 0, std::max(0, badge_x - margin()), height};
        screen.clip(&title_area);
        screen.text(margin(), 0, title, ink);
        screen.clip(nullptr);
        screen.text(badge_x, 0, indicator, accent);
    } else {
        screen.text(margin(), 0, title, ink);
    }
    const auto status_y = screen.height() - 3 * height;
    if (browser_) {
        render_browser(height, status_y);
        screen.text(margin(), status_y, "F5 Rename  F6 Copy  F7 Move  F9 Dir  F10 Recent  Del", muted);
    } else {
        update_view();
        const SDL_Rect editor{0, height, editor_width(), status_y - height};
        screen.clip(&editor);
        const auto from = std::min(document_.cursor, document_.anchor);
        const auto to = std::max(document_.cursor, document_.anchor);
        const auto cursor_line = line_for(document_.cursor);
        const auto start_x = margin() - horizontal_;
        for (size_t i = top_; i < document_.lines().size() && i < top_ + rows(); ++i) {
            const auto row = line(i);
            const auto start = document_.lines()[i];
            const auto y = (i - top_ + 1) * height;
            if (from < to && from <= start + row.size() && to > start) {
                const auto left = screen.measure(row.substr(0, from > start ? from - start : 0));
                const auto right = screen.measure(row.substr(0, to - start));
                screen.rectangle(start_x + left, y, std::max(options_.terminal ? 1 : 3, right - left), height, highlight);
            }
            if (cursor_line == i) {
                const auto position = document_.cursor - start;
                const auto x = start_x + screen.measure(row.substr(0, position));
                screen.text(start_x, y, row.substr(0, position), ink);
                if (ime_ && !ime_->preedit.empty() && !on_prompt_) {
                    const auto end = x + screen.text(x, y, ime_->preedit, accent);
                    screen.rectangle(x, y + height - 5, end - x, 2, accent);
                    const auto length = static_cast<int>(ime_->preedit.size());
                    const auto preedit_byte = ime_->preedit_cursor < 0 ? length :
                        std::min(ime_->preedit_cursor, length);
                    const auto caret = x + screen.measure(
                        std::string_view(ime_->preedit).substr(0, preedit_byte));
                    screen.rectangle(caret, y + 4, 2, height - 9, accent);
                    screen.text(end, y, row.substr(position), ink);
                } else {
                    screen.text(x, y, row.substr(position), ink);
                    if (options_.terminal && !on_prompt_ && !on_confirm_) screen.caret(x, y);
                    else screen.rectangle(x, y + 4, 2, height - 9, accent);
                }
            } else {
                screen.text(start_x, y, row, ink);
            }
        }
        screen.clip(nullptr);
#ifdef TXEDIT_AI
        if (chat_visible_) render_chat(height, status_y);
#endif
        const auto current_line = line(cursor_line);
        const auto column = graphemes(current_line.substr(
            0, document_.cursor - document_.lines()[cursor_line])).size();
        screen.text(margin(), status_y, "UTF-8   Ln " + std::to_string(cursor_line + 1) +
                    " / Col " + std::to_string(column) + "   " +
                    std::to_string(document_.lines().size()) + " lines" +
                    (ime_ && ime_->available() ? "   Fcitx" : ""), muted);
    }

    if (ime_ && !ime_->candidates.empty() && !on_confirm_ && (!browser_ || on_prompt_)) {
        const auto count = std::min<size_t>(ime_->candidates.size(), rows());
        const int pane_width = editor_width();
        const int top = status_y - static_cast<int>(count) * height;
        const SDL_Rect popup{pane_width / 2, top, pane_width - pane_width / 2,
                             static_cast<int>(count) * height};
        screen.clip(&popup);
        screen.rectangle(popup.x, popup.y, popup.w, popup.h, panel);
        for (size_t i = 0; i < count; ++i) {
            const int y = top + static_cast<int>(i) * height;
            if (static_cast<int>(i) == ime_->selected)
                screen.rectangle(popup.x, y, popup.w, height, highlight);
            screen.text(popup.x + margin(), y, ime_->candidates[i], ink);
        }
        screen.clip(nullptr);
    }
    const auto banner = on_prompt_ ? prompt_label_ + prompt_text_ + (ime_ ? ime_->preedit : "") :
                        on_confirm_ ? confirmation_message_ : message_;
    screen.rectangle(0, status_y + height, width, height * 2, panel);
    screen.text(margin(), status_y + height, banner, accent);
    screen.text(margin(), status_y + 2 * height, browser_
        ? "Enter Open  Ctrl+S Save  F8 Save as  F3 New  F4 Sort"
        : options_.terminal ? "F1 Help  F2 Files  F3 Save  F4 Save as  F5 Find  F6 Replace  F12 Exit"
        : "F1 Help  F2 Files  F3 Save  F5 Find  F6 Replace  F7 Font  F8 AI  F11 VT  F12 Exit", muted);
    if (options_.terminal && on_prompt_)
        screen.caret(std::min(width - 1, margin() + screen.measure(banner)), status_y + height);
    screen.present();
    if (options_.probe && !scanout_reported_) {
        screen.report_scanout();
        scanout_reported_ = true;
    }
    if (options_.probe && input_at_ != Clock::time_point{}) {
        std::cerr << "SDL key event to present return: "
                  << std::chrono::duration<double, std::milli>(Clock::now() - input_at_).count()
                  << " ms\n";
        input_at_ = {};
    }
    redraw_ = false;
}

void App::show_message(std::string text) {
    message_ = std::move(text);
    message_until_ = Clock::now() + 4s;
    redraw_ = true;
}

void App::prompt(std::string label, std::function<void(std::string)> handler, std::string initial) {
    if (ime_ && (!ime_->preedit.empty() || !ime_->candidates.empty())) ime_->reset();
    prompt_label_ = std::move(label);
    prompt_text_ = std::move(initial);
    on_prompt_ = std::move(handler);
    on_confirm_ = {};
}

void App::confirm(const std::string& label, std::function<void()> handler) {
    if (ime_ && (!ime_->preedit.empty() || !ime_->candidates.empty())) ime_->reset();
    confirmation_message_ = label + ((options_.desktop || options_.terminal || options_.rgb565)
                                    ? "  [Enter/Esc]" : "  [Y/N]");
    redraw_ = true;
    on_confirm_ = std::move(handler);
}

void App::leave_document(const std::function<void()>& handler) {
    if (job_.valid()) {
        show_message("Save in progress. Try again when it completes.");
    } else if (dirty()) {
        confirm("Discard unsaved edits?", handler);
    } else {
        handler();
    }
}

void App::open_document(const fs::path& path) {
    if (!path.empty() && !is_document(path)) throw std::runtime_error("Expected .txt or .md");
    const fs::path absolute = path.empty() ? path : fs::absolute(path).lexically_normal();
    const auto version = path.empty() ? FileVersion{} : file_version(absolute);
    auto value = version.exists ? read_text(absolute) : std::string{};
    if (value.find("\r\n") != std::string::npos) {
        size_t output = 0;
        for (size_t i = 0; i < value.size(); ++i) {
            if (value[i] == '\r' && i + 1 < value.size() && value[i + 1] == '\n') continue;
            value[output++] = value[i];
        }
        value.resize(output);
    }
    if (version.exists && !(file_version(absolute) == version))
        throw std::runtime_error("File changed while opening it");
    if (ime_) ime_->reset();
    clear_recovery();
    document_ = Document(value);
    path_ = absolute;
    version_ = version;
    restored_ = false;
#ifdef TXEDIT_AI
    attachment_.clear();
    review_attachment_ = false;
#endif
    ++id_;
    top_ = 0;
    horizontal_ = 0;
    recovered_generation_ = std::numeric_limits<unsigned long long>::max();
    browser_ = false;
    if (version.exists) {
        recent_.erase(std::remove(recent_.begin(), recent_.end(), absolute), recent_.end());
        recent_.push_front(absolute);
        if (recent_.size() > 30) recent_.pop_back();
    }
}

void App::restore(Snapshot value) {
    document_ = Document(value.text);
    document_.cursor = document_.anchor = value.cursor;
    path_ = std::move(value.path);
    version_ = value.version;
    top_ = std::min(value.top, document_.lines().size() - 1);
    horizontal_ = static_cast<int>(std::min(value.horizontal, size_t(100000000)));
    keep_cursor_visible_ = false;
    restored_ = true;
    recovered_generation_ = document_.generation();
    show_message("Recovered unsaved document");
}

void App::clear_recovery() {
    if (recovery_.empty()) return;
    std::error_code error;
    fs::remove(recovery_, error);
    if (error) throw std::system_error(error, "remove recovery");
}

void App::load_preferences() {
    std::unique_ptr<GKeyFile, decltype(&g_key_file_free)> values(g_key_file_new(), g_key_file_free);
    const auto path = recovery_.parent_path() / "state.ini";
    if (!g_key_file_load_from_file(values.get(), path.c_str(), G_KEY_FILE_NONE, nullptr)) return;
    const auto font_size = g_key_file_get_integer(values.get(), "view", "font_size", nullptr);
    if (font_size >= 16 && font_size <= 40) options_.pixels = font_size;
    sort_by_time_ = g_key_file_get_boolean(values.get(), "files", "sort_by_time", nullptr);
    std::unique_ptr<gchar, decltype(&g_free)> directory(
        g_key_file_get_string(values.get(), "files", "directory", nullptr), g_free);
    std::error_code error;
    if (directory && fs::is_directory(directory.get(), error)) directory_ = directory.get();
    gsize size = 0;
    auto entries = std::unique_ptr<gchar*, decltype(&g_strfreev)>(
        g_key_file_get_string_list(values.get(), "files", "recent", &size, nullptr), g_strfreev);
    if (entries) {
        for (gsize i = 0; i < std::min<gsize>(size, 30); ++i)
            recent_.emplace_back(entries.get()[i]);
    }
}

void App::save_preferences() {
    if (recovery_.empty()) return;
    try {
        std::unique_ptr<GKeyFile, decltype(&g_key_file_free)> values(g_key_file_new(), g_key_file_free);
        g_key_file_set_integer(values.get(), "view", "font_size", options_.pixels);
        g_key_file_set_boolean(values.get(), "files", "sort_by_time", sort_by_time_);
        if (!directory_.empty() && valid_text(directory_.native()))
            g_key_file_set_string(values.get(), "files", "directory", directory_.c_str());
        std::vector<const gchar*> recent;
        for (const auto& path : recent_)
            if (valid_text(path.native())) recent.push_back(path.c_str());
        if (!recent.empty())
            g_key_file_set_string_list(values.get(), "files", "recent", recent.data(), recent.size());
        gsize length;
        auto bytes = std::unique_ptr<gchar, decltype(&g_free)>(
            g_key_file_to_data(values.get(), &length, nullptr), g_free);
        const auto path = recovery_.parent_path() / "state.ini";
        if (bytes) save_document({path, std::string(bytes.get(), length), 0, 0, 0, 0, 0, file_version(path)});
    } catch (const std::exception& error) {
        std::cerr << "Settings save: " << error.what() << '\n';
    }
}

void App::enqueue(bool recovery, fs::path path, FileVersion version) {
    auto snapshot = Snapshot{std::move(path), document_.text(), document_.cursor, top_,
        static_cast<size_t>(horizontal_), id_, document_.generation(), version};
    job_ = std::async(std::launch::async,
        [snapshot = std::move(snapshot), recovery, destination = recovery_]() mutable {
        SaveResult result{{}, {}, {}, recovery};
        try {
            if (recovery) save_recovery(destination, snapshot);
            else result.version = save_document(snapshot);
        } catch (const std::exception& error) {
            result.error = error.what();
        }
        std::string{}.swap(snapshot.text);
        result.snapshot = std::move(snapshot);
        return result;
    });
}

void App::save(const fs::path& path) {
    if (job_.valid()) {
        show_message("Save in progress. Try again when it completes.");
        return;
    }
    if (path.empty()) {
        prompt("Save as: ", [this, folder = working_directory()](const std::string& value) {
            if (!value.empty()) save(folder / fs::path(value));
        });
        return;
    }
    if (!is_document(path)) throw std::runtime_error("Expected .txt or .md");
    const auto absolute = fs::absolute(path).lexically_normal();
    const auto expected = file_version(absolute);
    if ((absolute == path_ && !(expected == version_)) ||
        (absolute != path_ && expected.exists)) {
        confirm("Destination exists or changed on disk. Overwrite?", [this, absolute, expected] {
            if (!(file_version(absolute) == expected)) {
                show_message("Destination changed again. Retry the save.");
                return;
            }
            if (job_.valid()) {
                show_message("Save in progress. Try again when it completes.");
                return;
            }
            enqueue(false, absolute, expected);
            show_message("Saving...");
        });
        return;
    }
    enqueue(false, absolute, expected);
    show_message("Saving...");
}

void App::complete_save() {
    if (!job_.valid() || job_.wait_for(0s) != std::future_status::ready) return;
    auto result = job_.get();
    if (!result.error.empty()) {
        show_message((result.recovery ? "Recovery save failed: " : "Save failed: ") + result.error);
    } else if (result.snapshot.document_id == id_) {
        if (result.recovery) {
            recovered_generation_ = result.snapshot.generation;
        } else {
            path_ = result.snapshot.path;
            version_ = *result.version;
            document_.mark_saved(result.snapshot.generation);
            if (browser_ && !show_recent_ && directory_ == path_.parent_path()) {
                try {
                    browse(directory_);
                    const auto saved = std::find_if(entries_.begin(), entries_.end(),
                        [this](const auto& entry) { return entry.path() == path_; });
                    if (saved != entries_.end()) selected_ = saved - entries_.begin();
                } catch (const fs::filesystem_error& error) {
                    std::cerr << "Unable to refresh document list: " << error.what() << '\n';
                }
            }
            if (result.snapshot.generation == document_.generation()) {
                restored_ = false;
                try {
                    clear_recovery();
                    recovered_generation_ = std::numeric_limits<unsigned long long>::max();
                    show_message("Saved");
                } catch (const std::exception& error) {
                    show_message(std::string("Saved, but recovery cleanup failed: ") + error.what());
                }
            } else {
                show_message("Saved earlier revision. New edits are unsaved.");
                next_recovery_ = Clock::now();
            }
        }
    }
    redraw_ = true;
}

void App::insert(const std::string& value) {
    if (on_prompt_) {
        if (value.find('\n') == std::string::npos && prompt_text_.size() + value.size() <= 4096)
            prompt_text_ += value;
    } else if (!browser_ && !on_confirm_) {
        const auto selected = std::max(document_.cursor, document_.anchor) -
                              std::min(document_.cursor, document_.anchor);
        if (document_.size() - selected + value.size() > document_limit) {
            show_message("Document size limit reached");
            return;
        }
        document_.insert(value);
        keep_cursor_visible_ = true;
    }
}

void App::move_cursor(size_t destination, bool select) {
    document_.cursor = destination;
    if (!select) document_.anchor = destination;
    keep_cursor_visible_ = true;
}

void App::search(size_t from) {
    if (query_.empty()) return;
    const auto text = document_.text();
    auto position = text.find(query_, from);
    if (position == std::string::npos) position = text.find(query_);
    if (position == std::string::npos) {
        show_message("No match");
        return;
    }
    document_.anchor = position;
    move_cursor(position + query_.size(), true);
    show_message("Match   Ctrl+G next");
}

void App::edit_key(const SDL_KeyboardEvent& event, const std::string& typed) {
    const auto symbol = event.keysym.sym;
    const bool ctrl = event.keysym.mod & KMOD_CTRL;
    const bool shift = event.keysym.mod & KMOD_SHIFT;
#ifdef TXEDIT_AI
    if (chat_key(symbol, ctrl, shift)) return;
#else
    if (symbol == SDLK_F8) {
        show_message("This build has AI disabled");
        return;
    }
#endif
    if (symbol == SDLK_F12 || (ctrl && symbol == SDLK_q)) {
        leave_document([this] { clear_recovery(); running_ = false; });
    } else if (symbol == SDLK_F3 || (ctrl && symbol == SDLK_s) ||
               (options_.terminal && symbol == SDLK_F4)) {
        save((ctrl && shift) || symbol == SDLK_F4 ? fs::path{} : path_);
    } else if (symbol == SDLK_F2) {
        browse(directory_.empty() ? working_directory() : directory_);
    } else if (symbol == SDLK_F1) {
        show_message("Ctrl+S Save  Ctrl+Shift+S Save as  Ctrl+C/X/V  Ctrl+Z/Y  Ctrl+G Next");
    } else if (symbol == SDLK_F7 && !options_.terminal) {
        prompt("Font size (16-40): ", [this](const std::string& value) {
            size_t end = 0;
            const auto size = std::stoi(value, &end);
            if (end != value.size() || size < 16 || size > 40)
                throw std::runtime_error("Font size must be between 16 and 40");
            display_->set_pixels(size);
            options_.pixels = size;
            keep_cursor_visible_ = true;
        }, std::to_string(options_.pixels));
    } else if (symbol == SDLK_F11 && vt_ && !options_.terminal) {
        if (options_.sysctrl_vt) {
            vt_stat current{};
            if (options_.sysctrl_vt == vt_ || ioctl(STDIN_FILENO, VT_GETSTATE, &current) < 0 ||
                !(current.v_state & (1u << options_.sysctrl_vt)))
                throw std::runtime_error("The configured SysCtrl VT is not open");
            pause_display();
            if (ioctl(STDIN_FILENO, VT_ACTIVATE, options_.sysctrl_vt) < 0) {
                resume_at_ = Clock::now();
                std::cerr << "SysCtrl VT switch failed: " << std::strerror(errno) << '\n';
            } else {
                std::cerr << "When finished with SysCtrl, return to tty" << vt_ << ".\n";
            }
        } else {
            pause_display();
        }
    } else if (symbol == SDLK_F5 || (ctrl && symbol == SDLK_f)) {
        prompt("Find: ", [this](std::string value) {
            query_ = std::move(value);
            search(document_.cursor);
        });
    } else if (symbol == SDLK_F6) {
        prompt("Find to replace: ", [this](std::string term) {
            if (term.empty()) return;
            prompt("Replace with: ", [this, term](const std::string& replacement) {
                query_ = term;
                search(document_.cursor);
                const auto start = std::min(document_.cursor, document_.anchor);
                const auto length = std::max(document_.cursor, document_.anchor) - start;
                if (document_.text().compare(start, length, term) == 0) {
                    insert(replacement);
                    show_message("Replaced one match");
                }
            });
        });
    } else if (ctrl && symbol == SDLK_g) {
        search(document_.cursor);
    } else if (ctrl && (symbol == SDLK_z || symbol == SDLK_y)) {
        if ((symbol == SDLK_z && shift) || symbol == SDLK_y) document_.redo();
        else document_.undo();
    } else if (ctrl && (symbol == SDLK_c || symbol == SDLK_x || symbol == SDLK_a)) {
        if (symbol == SDLK_a) {
            document_.anchor = 0;
            move_cursor(document_.size(), true);
        } else {
            const auto left = std::min(document_.cursor, document_.anchor);
            const auto right = std::max(document_.cursor, document_.anchor);
            if (left != right) {
                clipboard_ = document_.slice(left, right - left);
                if (symbol == SDLK_x) insert("");
            }
        }
    } else if (ctrl && symbol == SDLK_v) {
        if (!clipboard_.empty()) insert(clipboard_);
    } else if (symbol == SDLK_RETURN || symbol == SDLK_KP_ENTER || symbol == SDLK_TAB) {
        insert(symbol == SDLK_TAB ? "\t" : "\n");
    } else if (symbol == SDLK_HOME || symbol == SDLK_END || symbol == SDLK_LEFT ||
               symbol == SDLK_RIGHT || symbol == SDLK_UP || symbol == SDLK_DOWN ||
               symbol == SDLK_PAGEUP || symbol == SDLK_PAGEDOWN || symbol == SDLK_BACKSPACE ||
               symbol == SDLK_DELETE) {
        if ((symbol == SDLK_BACKSPACE || symbol == SDLK_DELETE) && document_.cursor != document_.anchor) {
            insert("");
            return;
        }
        const auto line_number = line_for(document_.cursor);
        const auto start = document_.lines()[line_number];
        const auto row = line(line_number);
        const auto column = document_.cursor - start;
        const auto stops = graphemes(row);
        const auto index = std::lower_bound(stops.begin(), stops.end(), column) - stops.begin();
        size_t destination = document_.cursor;
        switch (symbol) {
        case SDLK_HOME: destination = ctrl ? 0 : start; break;
        case SDLK_END: destination = ctrl ? document_.size() : start + row.size(); break;
        case SDLK_BACKSPACE:
        case SDLK_LEFT: destination = index > 0 ? start + stops[index - 1] : start ? start - 1 : 0; break;
        case SDLK_RIGHT:
        case SDLK_DELETE: {
            const auto next = std::upper_bound(stops.begin(), stops.end(), column);
            destination = next != stops.end() ? start + *next : std::min(document_.size(), start + row.size() + 1);
            break;
        }
        default: {
            const auto distance = (symbol == SDLK_PAGEUP || symbol == SDLK_PAGEDOWN) ? rows() : 1;
            const auto target = (symbol == SDLK_UP || symbol == SDLK_PAGEUP)
                ? line_number - std::min(line_number, distance)
                : std::min(line_number + distance, document_.lines().size() - 1);
            const auto target_stops = graphemes(line(target));
            destination = document_.lines()[target] + target_stops[std::min<size_t>(index, target_stops.size() - 1)];
        }
        }
        if (symbol == SDLK_BACKSPACE || symbol == SDLK_DELETE) {
            document_.anchor = destination;
            insert("");
        } else {
            move_cursor(destination, shift);
        }
    } else if (!typed.empty()) {
        insert(typed);
    }
}

fs::path App::working_directory() const {
    if (!browser_ && !path_.empty()) return path_.parent_path();
    if (!directory_.empty()) return directory_;
    return fs::current_path();
}

void App::browse(const fs::path& directory) {
    auto absolute = fs::canonical(directory);
    std::vector<fs::directory_entry> children;
    if (absolute != absolute.root_path()) children.emplace_back(absolute.parent_path());
    const size_t head = children.size();
    if (show_recent_) {
        for (const auto& path : recent_)
            if (fs::is_regular_file(fs::symlink_status(path))) children.emplace_back(path);
        if (head) children.erase(children.begin());
    } else {
        for (const auto& entry : fs::directory_iterator(absolute)) {
            const auto status = entry.symlink_status();
            if (fs::is_directory(status) || (fs::is_regular_file(status) && is_document(entry.path())))
                children.push_back(entry);
        }
        std::sort(children.begin() + head, children.end(), [this](const auto& a, const auto& b) {
            if (a.is_directory() != b.is_directory()) return a.is_directory();
            if (sort_by_time_) {
                const auto left = a.last_write_time();
                const auto right = b.last_write_time();
                if (left != right) return left > right;
            }
            return a.path().filename() < b.path().filename();
        });
    }
    directory_ = std::move(absolute);
    entries_ = std::move(children);
    selected_ = browser_top_ = 0;
    if (!browser_ && ime_) ime_->reset();
    browser_ = true;
    message_.clear();
}

void App::render_browser(int y, int bottom) {
    auto& screen = *display_;
    const auto height = screen.line_height();
    const auto middle = screen.width() / 2;
    const auto count = std::max(1, (bottom - y) / height);
    if (selected_ < browser_top_) browser_top_ = selected_;
    if (selected_ >= browser_top_ + count) browser_top_ = selected_ - count + 1;
    for (int row = 0; row < count && browser_top_ + row < entries_.size(); ++row) {
        const auto i = browser_top_ + row;
        const auto& entry = entries_[i];
        const auto position = y + row * height;
        if (i == selected_) screen.rectangle(0, position, middle, height, highlight);
        std::error_code error;
        const auto label = !show_recent_ && entry.path() == directory_.parent_path()
            ? ".." : entry.path().filename().string();
        screen.text(margin(), position, entry.is_directory(error) ? "[" + label + "]" : label, ink);
    }
    screen.rectangle(middle, y, screen.width() - middle, bottom - y, panel);
    if (selected_ >= entries_.size()) return;
    const auto& entry = entries_[selected_];
    std::error_code error;
    if (!fs::is_regular_file(entry.symlink_status(error))) return;
    const auto size = entry.file_size(error);
    if (!error) screen.text(middle + margin(), y, std::to_string(size) + " bytes", accent);
    // Nonblocking, no-follow opening also handles an entry replaced since listing.
    const auto fd = open(entry.path().c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0) return;
    char preview[8192];
    struct stat info{};
    const auto bytes = fstat(fd, &info) == 0 && S_ISREG(info.st_mode) ? read(fd, preview, sizeof preview) : 0;
    close(fd);
    if (bytes <= 0) return;
    struct tm timestamp{};
    char date[40]{};
    if (localtime_r(&info.st_mtime, &timestamp)) {
        std::strftime(date, sizeof date, "%Y-%m-%d %H:%M", &timestamp);
        screen.text(middle + margin(), y + height, date, muted);
    }
    auto value = std::string_view(preview, bytes);
    for (int row = 2; row < count && !value.empty(); ++row) {
        const auto newline = value.find('\n');
        screen.text(middle + margin(), y + row * height, value.substr(0, newline), muted);
        if (newline == std::string_view::npos) break;
        value.remove_prefix(newline + 1);
    }
}

void App::browser_key(const SDL_Keysym& keysym) {
    const auto key = keysym.sym;
    const bool save_shortcut = key == SDLK_s && (keysym.mod & KMOD_CTRL);
    if (key == SDLK_ESCAPE || key == SDLK_F2) {
        browser_ = false;
    } else if (key == SDLK_F8 || save_shortcut) {
        save(key == SDLK_F8 || (keysym.mod & KMOD_SHIFT) ? fs::path{} : path_);
    } else if (key == SDLK_F3) {
        leave_document([this] { open_document({}); });
    } else if (key == SDLK_F4 || key == SDLK_F10) {
        if (key == SDLK_F4) sort_by_time_ = !sort_by_time_;
        else show_recent_ = !show_recent_;
        browse(directory_);
    } else if (key == SDLK_F9) {
        prompt("New directory name: ", [this](const std::string& value) {
            const fs::path name(value);
            if (name.empty() || name != name.filename() || name == "." || name == "..")
                throw std::runtime_error("Enter a directory name");
            if (!fs::create_directory(directory_ / name)) throw std::runtime_error("Already exists");
            browse(directory_);
        });
    } else if (key == SDLK_UP || key == SDLK_DOWN) {
        if (key == SDLK_UP && selected_) --selected_;
        if (key == SDLK_DOWN && selected_ + 1 < entries_.size()) ++selected_;
    } else if (key == SDLK_BACKSPACE && directory_ != directory_.root_path()) {
        show_recent_ = false;
        browse(directory_.parent_path());
    } else if (selected_ < entries_.size()) {
        const auto source = entries_[selected_].path();
        const auto status = fs::symlink_status(source);
        if (key == SDLK_RETURN || key == SDLK_KP_ENTER) {
            if (fs::is_directory(status)) browse(source);
            else if (fs::is_regular_file(status)) leave_document([this, source] { open_document(source); });
        } else if (fs::is_regular_file(status) && key == SDLK_DELETE) {
            if (source == path_) throw std::runtime_error("Close the current document before deleting it");
            const auto expected = file_version(source);
            confirm("Delete " + source.filename().string() + "?", [this, source, expected] {
                if (!(file_version(source) == expected)) throw std::runtime_error("Source changed");
                if (!fs::remove(source)) throw std::runtime_error("Source disappeared");
                browse(directory_);
            });
        } else if (fs::is_regular_file(status) &&
                   (key == SDLK_F5 || key == SDLK_F6 || key == SDLK_F7)) {
            const bool move = key != SDLK_F6;
            if (move && source == path_)
                throw std::runtime_error("Close the current document before moving it");
            const auto expected = file_version(source);
            prompt(key == SDLK_F5 ? "Rename to: " : move ? "Move to: " : "Copy to: ",
                   [this, source, expected, move, key](const std::string& value) {
                if (value.empty()) return;
                fs::path target(value);
                if (key == SDLK_F5 && target != target.filename())
                    throw std::runtime_error("Enter a file name");
                target = fs::absolute(directory_ / target).lexically_normal();
                if (target == source || target == path_ || !is_document(target))
                    throw std::runtime_error("Choose a different .txt or .md destination");
                const auto target_version = file_version(target);
                const auto transfer = [this, source, expected, move, target, target_version] {
                    if (!(file_version(source) == expected)) throw std::runtime_error("Source changed");
                    auto text = read_text(source);
                    if (!(file_version(source) == expected)) throw std::runtime_error("Source changed while reading it");
                    save_document({target, std::move(text), 0, 0, 0, 0, 0, target_version});
                    if (move) {
                        if (!(file_version(source) == expected) || !fs::remove(source))
                            throw std::runtime_error("Copy saved; source could not be removed");
                    }
                    browse(directory_);
                };
                if (target_version.exists) confirm("Overwrite destination?", transfer);
                else transfer();
            });
        }
    }
}

void App::key(const SDL_KeyboardEvent& event, const std::string& console_text) {
    const bool text_events = options_.desktop || options_.terminal || options_.rgb565;
    const auto typed = text_events ? console_text : key_text(event.keysym, options_.jis);
    const auto symbol = event.keysym.sym;
    if (options_.probe && event.type == SDL_KEYDOWN) input_at_ = Clock::now();
    const bool half_full = options_.rgb565 && event.keysym.scancode == SDL_SCANCODE_LANG5;
    const bool toggle_shortcut = options_.rgb565 && symbol == SDLK_k &&
                                 (event.keysym.mod & KMOD_CTRL);
    if (half_full || (toggle_shortcut && ime_)) {
        if (ime_ && event.type == SDL_KEYDOWN && !event.repeat &&
            (!browser_ || on_prompt_) && !on_confirm_) show_message(ime_->toggle());
        return;
    }
    if (options_.rgb565 && event.type == SDL_KEYDOWN &&
        (event.keysym.mod & KMOD_CTRL) && (event.keysym.mod & KMOD_ALT) &&
        symbol >= SDLK_F1 && symbol <= SDLK_F12) {
        const int target = symbol - SDLK_F1 + 1;
        if (!event.repeat && target != vt_) {
            pause_display();
            if (ioctl(STDIN_FILENO, VT_ACTIVATE, target) < 0) {
                resume_at_ = Clock::now();
                std::cerr << "VT switch failed: " << std::strerror(errno) << '\n';
            }
        }
        return;
    }
    if (ime_ && ime_->available() && (!browser_ || on_prompt_) && !on_confirm_) {
        const bool handled = ime_->key(event, typed);
        if (options_.rgb565 && !display_->physical_keys() && event.type == SDL_KEYDOWN) {
            auto release = event;
            release.type = SDL_KEYUP;
            release.state = SDL_RELEASED;
            ime_->key(release, typed);
        }
        if (handled) {
            redraw_ = true;
            return;
        }
    }
    if (event.type != SDL_KEYDOWN) return;
    redraw_ = true;
    if (on_confirm_) {
        if (text_events ? (symbol == SDLK_RETURN || symbol == SDLK_KP_ENTER) : symbol == SDLK_y) {
            auto handler = std::move(on_confirm_);
            on_confirm_ = {};
            message_.clear();
            handler();
        } else if ((!text_events && symbol == SDLK_n) || symbol == SDLK_ESCAPE) {
            on_confirm_ = {};
            show_message("Cancelled");
        }
        return;
    }
    if (on_prompt_) {
        if (symbol == SDLK_ESCAPE) {
            on_prompt_ = {};
            if (ime_) ime_->reset();
        } else if (symbol == SDLK_RETURN || symbol == SDLK_KP_ENTER) {
            auto handler = std::move(on_prompt_);
            on_prompt_ = {};
            handler(std::move(prompt_text_));
        } else if (symbol == SDLK_BACKSPACE && !prompt_text_.empty()) {
            const auto stops = graphemes(prompt_text_);
            prompt_text_.resize(stops[stops.size() - 2]);
        } else if (!typed.empty()) {
            insert(typed);
        }
        return;
    }
    if (browser_) browser_key(event.keysym);
    else edit_key(event, typed);
    keep_cursor_visible_ = true;
}

#ifdef TXEDIT_AI
void App::toggle_chat() {
    if (!chat_ && !chat_visible_) {
        const auto config = config_path();
        std::unique_ptr<GKeyFile, decltype(&g_key_file_free)>
            keys(g_key_file_new(), g_key_file_free);
        if (!g_key_file_load_from_file(keys.get(), config.c_str(), G_KEY_FILE_NONE, nullptr) ||
            !g_key_file_get_boolean(keys.get(), "ai", "enabled", nullptr)) {
            show_message("AI is disabled. Run txedit --setup to enable it.");
            return;
        }
        auto setting = [&](const char* name) {
            std::unique_ptr<gchar, decltype(&g_free)> value(
                g_key_file_get_string(keys.get(), "ai", name, nullptr), g_free);
            return std::string(value ? value.get() : "");
        };
        ChatSettings settings;
        settings.base_url = setting("base_url");
        settings.model = setting("model");
        settings.system = setting("system_prompt");
        const auto key_name = setting("api_key_env");
        if (!key_name.empty()) settings.key_env = key_name;
        const auto timeout = g_key_file_get_integer(keys.get(), "ai", "timeout", nullptr);
        if (timeout > 0) settings.timeout = std::min(timeout, 600);
        if (recovery_.empty()) {
            show_message("AI is unavailable in probe mode");
            return;
        }
        chat_ = std::make_unique<Chat>(std::move(settings), recovery_.parent_path() / "chat.json");
    }
    chat_visible_ = !chat_visible_;
    keep_cursor_visible_ = true;
}

void App::render_chat(int y, int bottom) {
    auto& screen = *display_;
    const auto start_x = editor_width();
    const auto height = screen.line_height();
    const SDL_Rect area{start_x, y, screen.width() - start_x, bottom - y};
    screen.clip(&area);
    screen.rectangle(area.x, area.y, area.w, area.h, panel);
    const auto focus = review_attachment_ ? "Attachment preview" : "AI chat   " + chat_->status();
    screen.text(start_x + margin(), y, focus, accent);
    screen.text(start_x + margin(), y + height,
                options_.terminal ? "F7 Ask   Ctrl+T Attach" : "Ctrl+Enter Ask   Ctrl+T Attach", muted);
    screen.text(start_x + margin(), y + 2 * height, "F4 Insert  F9 New  F10 Load", muted);
    const auto response = review_attachment_ ? attachment_ : chat_->answer();
    size_t offset = 0;
    size_t row = 0;
    int position_y = y + 3 * height;
    while (offset < response.size() && position_y < bottom) {
        const auto end = response.find('\n', offset);
        const auto text = std::string_view(response).substr(offset,
            end == std::string::npos ? std::string::npos : end - offset);
        size_t from = 0;
        if (text.empty() && row++ >= chat_top_) position_y += height;
        while (from < text.size() && position_y < bottom) {
            size_t to = from;
            int used = 0;
            while (to < text.size()) {
                const auto next = g_utf8_next_char(text.data() + to) - text.data();
                used += screen.measure(text.substr(to, next - to));
                if (used > area.w - 2 * margin() && to > from) break;
                to = next;
            }
            if (row++ >= chat_top_) {
                screen.text(start_x + margin(), position_y, text.substr(from, to - from), ink);
                position_y += height;
            }
            from = to;
        }
        if (end == std::string::npos) break;
        offset = end + 1;
    }
    screen.clip(nullptr);
}

bool App::chat_key(SDL_Keycode symbol, bool ctrl, bool shift) {
    if (symbol == SDLK_F8) {
        toggle_chat();
        return true;
    }
    if (!chat_visible_ || !chat_) return false;
    if (symbol == SDLK_ESCAPE && chat_->busy()) {
        chat_->cancel();
        show_message("Cancelling…");
    } else if (symbol == SDLK_ESCAPE && review_attachment_) {
        review_attachment_ = false;
        chat_top_ = 0;
    } else if (symbol == SDLK_F9 && !chat_->busy()) {
        chat_->new_chat();
        attachment_.clear();
        review_attachment_ = false;
        chat_top_ = 0;
    } else if (symbol == SDLK_F10 && !chat_->busy()) {
        chat_->reopen();
        review_attachment_ = false;
        chat_top_ = 0;
    } else if (ctrl && symbol == SDLK_t) {
        const auto start = std::min(document_.cursor, document_.anchor);
        const auto count = std::max(document_.cursor, document_.anchor) - start;
        if (!count || count > 32768) {
            show_message("Select 1–32768 bytes to attach");
            return true;
        }
        attachment_ = document_.slice(start, count);
        review_attachment_ = true;
        chat_top_ = 0;
        show_message("Ctrl+PgUp/PgDn to review. Ctrl+Enter composes a message.");
    } else if (ctrl && (symbol == SDLK_PAGEUP || symbol == SDLK_PAGEDOWN)) {
        const auto step = std::max<size_t>(1, rows() - 3);
        if (symbol == SDLK_PAGEUP) chat_top_ -= std::min(step, chat_top_);
        else chat_top_ = std::min<size_t>(chat_top_ + step, chat_->answer().size() + attachment_.size());
    } else if (ctrl && shift && symbol == SDLK_c && !chat_->answer().empty()) {
        clipboard_ = chat_->answer();
        show_message("AI answer copied");
    } else if (symbol == SDLK_F4 && !chat_->busy() && !chat_->answer().empty()) {
        confirm("Insert AI answer into the document?", [this] { insert(chat_->answer()); });
    } else if (!chat_->busy() && ((options_.terminal && symbol == SDLK_F7) ||
                                 (ctrl && (symbol == SDLK_RETURN || symbol == SDLK_KP_ENTER)))) {
        auto attached = review_attachment_ ? attachment_ : std::string{};
        prompt("Message: ", [this, attached = std::move(attached)](std::string value) {
            if (value.empty()) return;
            const auto send = [this, value = std::move(value), attached] {
                chat_->send(attached.empty() ? value : value + "\n\n" + attached);
                attachment_.clear();
                review_attachment_ = false;
                chat_top_ = 0;
            };
            if (attached.empty()) send();
            else confirm("Send the message and the previewed attachment?", send);
        });
    } else {
        return false;
    }
    return true;
}
#endif

void App::start_display() {
    if (options_.terminal || options_.rgb565) {
        if (options_.rgb565 && SDL_InitSubSystem(SDL_INIT_EVENTS) < 0)
            throw std::runtime_error(SDL_GetError());
        display_ = std::make_unique<EditorDisplay>(false, false, false, options_.terminal,
                                                   options_.rgb565, options_.console_jis, options_.font, options_.pixels);
        return;
    }
    if (SDL_InitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS) < 0)
        throw std::runtime_error(SDL_GetError());
    const std::string_view driver = SDL_GetCurrentVideoDriver();
    if (options_.desktop && (driver == "offscreen" || driver == "dummy"))
        throw std::runtime_error("No desktop display available. Run from a graphical Ubuntu/WSLg terminal.");
    display_ = std::make_unique<EditorDisplay>(options_.cpu, options_.smoke, options_.desktop, false, false, false,
                                               options_.font, options_.pixels);
    if (options_.desktop) SDL_StartTextInput();
    else SDL_StopTextInput();
}

void App::pause_display() {
    if (ime_) {
        ime_->reset();
        ime_->focus(false);
    }
    display_.reset();
    SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS);
    resume_at_ = Clock::now() + 8s;
    next_resume_retry_ = {};
    left_vt_ = false;
    std::cerr << "EditorDisplay released. Switch away and back within 8 seconds to test VT reacquisition.\n";
}

void App::resume_display() {
    vt_stat status{};
    if (vt_ && (ioctl(STDIN_FILENO, VT_GETSTATE, &status) < 0 || status.v_active != vt_)) {
        left_vt_ = true;
        return;
    }
    const auto now = Clock::now();
    if ((!left_vt_ && now < resume_at_) || now < next_resume_retry_) return;
    try {
        start_display();
    } catch (const std::exception& error) {
        SDL_QuitSubSystem(SDL_INIT_VIDEO | SDL_INIT_EVENTS);
        next_resume_retry_ = now + 1s;
        std::cerr << "Display reacquisition: " << error.what() << '\n';
        return;
    }
    if (ime_) ime_->focus(true);
    show_message("VT display reacquired");
    scanout_reported_ = false;
    redraw_ = true;
}

void App::sleep_changed(bool sleeping) {
    sleeping_ = sleeping;
    if (sleeping) {
#ifdef TXEDIT_AI
        if (chat_ && chat_->busy()) chat_->cancel();
#endif
        prepare_pending_ = true;
        sleep_save_started_ = false;
        if (display_) pause_display();
    } else {
        prepare_pending_ = false;
        sleep_->release();
        sleep_->acquire();
        left_vt_ = true;
        if (ime_) ime_->reset();
        redraw_ = true;
    }
}

void App::prepare_sleep() {
    if (!prepare_pending_ || job_.valid()) return;
    if (!sleep_save_started_ && !recovery_.empty() && dirty() &&
        recovered_generation_ != document_.generation()) {
        try {
            enqueue(true, path_, version_);
            sleep_save_started_ = true;
            return;
        } catch (const std::exception& error) {
            show_message(error.what());
        }
    }
    prepare_pending_ = false;
    sleep_->release();
}

int App::run() {
    if (!options_.probe && !options_.smoke) {
        const auto state = state_directory();
        fs::create_directories(state);
        lock_ = open((state / "session.lock").c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
        if (lock_ < 0 || flock(lock_, LOCK_EX | LOCK_NB) < 0)
            throw std::runtime_error("Unable to lock the TXEdit session");
        recovery_ = state / "recovery";
        load_preferences();
    }
    const auto begin = Clock::now();
    const bool use_fcitx = options_.ime && !options_.smoke && !options_.desktop && !options_.terminal;
    if (use_fcitx) {
        try {
            start_fcitx();
        } catch (const std::exception& error) {
            std::cerr << "Fcitx: " << error.what() << '\n';
        }
    }
    const char* tty = ttyname(STDIN_FILENO);
    if (tty && std::string_view(tty).substr(0, 8) == "/dev/tty") {
        const int number = std::atoi(tty + 8);
        if (number > 0 && number <= 63) vt_ = number;
    }
    if (!options_.desktop && !options_.terminal) {
        SDL_SetHint(SDL_HINT_VIDEODRIVER, options_.smoke ? "dummy" : "KMSDRM");
        SDL_SetHint("SDL_IM_MODULE", "none");
    }
    start_display();
    if (use_fcitx)
        ime_ = std::make_unique<Ime>([this](const std::string& text) { insert(text); });
    if (options_.probe || options_.smoke) {
        document_ = Document("TXEdit DRM / IME probe\n日本語入力の検証。かな漢字変換\n"
                             "Press F11 to release resources for a VT round trip.");
        document_.cursor = document_.anchor = document_.size();
    } else if (auto recovered = load_recovery(recovery_)) {
        restore(std::move(*recovered));
        if (!options_.path.empty()) message_ += " (command-line path deferred)";
    } else {
        open_document(options_.path);
    }
    if (message_.empty() && options_.rgb565 && ime_)
        show_message(ime_->available() ? "Fcitx connected   Ctrl+K / Hankaku-Zenkaku: switch input method" :
                                       "Fcitx unavailable   Run txedit --setup");
    if (!options_.smoke && !options_.desktop && !options_.terminal)
        sleep_ = std::make_unique<SleepMonitor>([this](bool sleeping) { sleep_changed(sleeping); });
    while (running_) {
        while (g_main_context_iteration(nullptr, FALSE)) {}
        if (ime_ && ime_->changed) {
            ime_->changed = false;
            redraw_ = true;
        }
        if (!message_.empty() && Clock::now() >= message_until_) {
            message_.clear();
            redraw_ = true;
        }
        complete_save();
#ifdef TXEDIT_AI
        if (chat_ && chat_->poll()) redraw_ = true;
#endif
        prepare_sleep();
        if (sleeping_) {
            SDL_Delay(20);
            continue;
        }
        if (!recovery_.empty() && !dirty() && !job_.valid() &&
            recovered_generation_ != std::numeric_limits<unsigned long long>::max()) {
            try {
                clear_recovery();
            } catch (const std::exception& error) {
                show_message(error.what());
                redraw_ = true;
            }
            recovered_generation_ = std::numeric_limits<unsigned long long>::max();
        }
        if (!recovery_.empty() && dirty() && !job_.valid() &&
            recovered_generation_ != document_.generation() && Clock::now() >= next_recovery_) {
            enqueue(true, path_, version_);
            next_recovery_ = Clock::now() + 5s;
        }
        if (!display_) {
            resume_display();
            if (!display_) {
                SDL_Delay(70);
                continue;
            }
        }
        if (redraw_) {
            render();
            if (first_frame_) {
                if (options_.probe || options_.smoke)
                    std::cerr << "Startup to first present return: "
                              << std::chrono::duration<double, std::milli>(Clock::now() - begin).count()
                              << " ms\n";
                first_frame_ = false;
                if (options_.smoke) break;
            }
        }
        SDL_Event event{};
        bool background = ime_ || job_.valid();
#ifdef TXEDIT_AI
        background = background || (chat_ && chat_->busy());
#endif
        std::string typed;
        if (!display_->wait_event(event, typed, background ? 20 : 100)) continue;
        try {
            if (event.type == SDL_QUIT)
                leave_document([this] { clear_recovery(); running_ = false; });
            else if (event.type == SDL_KEYDOWN || event.type == SDL_KEYUP)
                key(event.key, typed);
            else if (options_.rgb565 && event.type == SDL_TEXTINPUT) {
                SDL_KeyboardEvent console_key{};
                console_key.type = SDL_KEYDOWN;
                console_key.timestamp = SDL_GetTicks();
                console_key.state = SDL_PRESSED;
                key(console_key, event.text.text);
            } else if ((options_.desktop || options_.terminal) && event.type == SDL_TEXTINPUT) {
                insert(event.text.text);
                redraw_ = true;
            } else if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_EXPOSED) {
                keep_cursor_visible_ = true;
                redraw_ = true;
            }
        } catch (const std::exception& error) {
            show_message(error.what());
            redraw_ = true;
        }
    }
    save_preferences();
    sleep_.reset();
    ime_.reset();
    display_.reset();
    SDL_Quit();
    if (lock_ >= 0) close(lock_);
    return 0;
}
}

int main(int argc, char** argv) {
    try {
        if (argc == 2 && std::string_view(argv[1]) == "--setup") {
            if (isatty(STDIN_FILENO) && isatty(STDOUT_FILENO)) prepare_fcitx_session(argv);
            return run_setup();
        }
        Options options;
        for (int i = 1; i < argc; ++i) {
            const std::string_view arg = argv[i];
            if (arg == "--help") {
                std::cout << "Usage: txedit [--probe | --smoke | --desktop | --terminal] [--cpu | --gles2 | --drm-rgb565] "
                             "[--font PATH] [--no-ime] [--jis | --us] [--sysctrl-vt N] [FILE.txt|FILE.md]\n"
                             "       txedit --setup\n";
                return 0;
            }
            if (arg == "--probe") options.probe = true;
            else if (arg == "--smoke") options.smoke = true;
            else if (arg == "--desktop") options.desktop = true;
            else if (arg == "--terminal") options.terminal = true;
            else if (arg == "--drm-rgb565") options.rgb565 = true;
            else if (arg == "--cpu") options.cpu = true;
            else if (arg == "--gles2") options.cpu = false;
            else if (arg == "--no-ime") options.ime = false;
            else if (arg == "--jis") options.jis = options.console_jis = true;
            else if (arg == "--us") options.jis = options.console_jis = false;
            else if (arg == "--font" && i + 1 < argc) {
                options.font = argv[++i];
            }
            else if (arg == "--sysctrl-vt" && i + 1 < argc) {
                const std::string value = argv[++i];
                size_t end = 0;
                options.sysctrl_vt = std::stoi(value, &end);
                if (end != value.size() || options.sysctrl_vt < 1 || options.sysctrl_vt > 12)
                    throw std::runtime_error("SysCtrl VT must be between 1 and 12");
            }
            else if (!arg.empty() && arg.front() != '-' && options.path.empty()) options.path = argv[i];
            else throw std::runtime_error("Unknown or incomplete argument");
        }
#ifndef TXEDIT_FREETYPE
        if (!options.smoke && !options.desktop && !options.terminal)
            throw std::runtime_error("Diagnostic font build requires --smoke, --desktop or --terminal");
#endif
        if (static_cast<int>(options.desktop) + options.smoke + options.probe + options.terminal > 1)
            throw std::runtime_error("Choose one display mode");
        if (options.rgb565 && (options.desktop || options.terminal || options.smoke))
            throw std::runtime_error("--drm-rgb565 requires a physical console");
        if (options.ime && !options.smoke && !options.desktop && !options.terminal)
            prepare_fcitx_session(argv);
        return App(std::move(options)).run();
    } catch (const std::exception& error) {
        SDL_Quit();
        std::cerr << "TXEdit: " << error.what() << '\n';
        return 1;
    }
}

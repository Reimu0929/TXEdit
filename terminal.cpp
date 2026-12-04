#include "terminal.hpp"

#include <algorithm>
#include <clocale>
#include <cwchar>
#include <glib.h>
#include <ncurses.h>
#include <stdexcept>
#include <unistd.h>

TerminalDisplay::TerminalDisplay() {
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
        throw std::runtime_error("--terminal requires an interactive terminal");
    std::setlocale(LC_CTYPE, "");
    if (!initscr()) throw std::runtime_error("Cannot initialize ncurses");
    raw();
    noecho();
    keypad(stdscr, TRUE);
    set_escdelay(35);
}

TerminalDisplay::~TerminalDisplay() { endwin(); }
int TerminalDisplay::width() const { return getmaxx(stdscr); }
int TerminalDisplay::height() const { return getmaxy(stdscr); }

void TerminalDisplay::begin() {
    erase();
    clip(nullptr);
    cursor_x_ = cursor_y_ = -1;
}

void TerminalDisplay::clip(const SDL_Rect* region) {
    const SDL_Rect screen{0, 0, width(), height()};
    region_ = screen;
    if (region) SDL_IntersectRect(&screen, region, &region_);
}

void TerminalDisplay::rectangle(SDL_Rect box) {
    SDL_Rect area;
    if (!SDL_IntersectRect(&box, &region_, &area)) return;
    for (int y = area.y; y < area.y + area.h; ++y)
        mvhline(y, area.x, ' ' | A_REVERSE, area.w);
}

int TerminalDisplay::text(int x, int y, std::string_view value) {
    const auto start = x;
    for (size_t i = 0; i < value.size(); ) {
        if (y >= 0 && x >= region_.x + region_.w) break;
        const auto* bytes = value.data() + i;
        auto code = g_utf8_get_char_validated(bytes, value.size() - i);
        const bool invalid = code == gunichar(-1) || code == gunichar(-2);
        i += invalid ? 1 : g_utf8_next_char(bytes) - bytes;
        if (invalid || !code) code = 0xfffd;
        wchar_t character = static_cast<wchar_t>(code);
        int columns = wcwidth(character);
        if (character == L'\t') {
            character = L' ';
            columns = 4;
        } else if (columns < 0) {
            character = L'?';
            columns = 1;
        }
        if (y >= region_.y && y < region_.y + region_.h &&
            x >= region_.x && x + columns <= region_.x + region_.w) {
            if (columns == 0) {
                if (x > region_.x) {
                    cchar_t previous;
                    wchar_t cluster[CCHARW_MAX + 1]{};
                    attr_t attrs;
                    short pair;
                    const int base = x - 1;
                    if (mvin_wch(y, base, &previous) != ERR &&
                        getcchar(&previous, cluster, &attrs, &pair, nullptr) != ERR) {
                        const size_t count = std::wcslen(cluster);
                        const int origin = x - std::max(1, wcwidth(cluster[0]));
                        if (count && count < CCHARW_MAX && origin >= region_.x) {
                            cluster[count] = character;
                            if (setcchar(&previous, cluster, attrs, pair, nullptr) != ERR)
                                mvadd_wch(y, origin, &previous);
                        }
                    }
                }
            } else {
                const attr_t attrs = mvinch(y, x) & A_REVERSE;
                wchar_t glyph[]{character, L'\0'};
                cchar_t rendered;
                if (setcchar(&rendered, glyph, attrs, 0, nullptr) != ERR) {
                    mvadd_wch(y, x, &rendered);
                    if (columns == 4)
                        for (int k = 1; k < columns; ++k) mvadd_wch(y, x + k, &rendered);
                }
            }
        }
        x += columns;
    }
    return x - start;
}

void TerminalDisplay::caret(int x, int y) {
    cursor_x_ = x;
    cursor_y_ = y;
}

void TerminalDisplay::present() {
    const bool visible = cursor_x_ >= 0 && cursor_x_ < width() &&
                         cursor_y_ >= 0 && cursor_y_ < height();
    curs_set(visible ? 1 : 0);
    if (visible) move(cursor_y_, cursor_x_);
    refresh();
}

bool TerminalDisplay::wait_event(SDL_Event& event, int milliseconds) {
    timeout(milliseconds);
    wint_t value = 0;
    const auto result = get_wch(&value);
    if (result == ERR) return false;
    if (result == KEY_CODE_YES && value == KEY_RESIZE) {
        event.type = SDL_WINDOWEVENT;
        event.window.event = SDL_WINDOWEVENT_EXPOSED;
        return true;
    }
    SDL_Keycode key = SDLK_UNKNOWN;
    Uint16 mod = KMOD_NONE;
    if (result == KEY_CODE_YES) {
        if (value >= KEY_F(1) && value <= KEY_F(12)) key = SDLK_F1 + value - KEY_F(1);
        switch (value) {
        case KEY_UP: key = SDLK_UP; break;
        case KEY_DOWN: key = SDLK_DOWN; break;
        case KEY_LEFT: key = SDLK_LEFT; break;
        case KEY_RIGHT: key = SDLK_RIGHT; break;
        case KEY_HOME: key = SDLK_HOME; break;
        case KEY_END: key = SDLK_END; break;
        case KEY_PPAGE: key = SDLK_PAGEUP; break;
        case KEY_NPAGE: key = SDLK_PAGEDOWN; break;
        case KEY_BACKSPACE: key = SDLK_BACKSPACE; break;
        case KEY_DC: key = SDLK_DELETE; break;
        case KEY_ENTER: key = SDLK_RETURN; break;
        case KEY_SLEFT: key = SDLK_LEFT; mod = KMOD_SHIFT; break;
        case KEY_SRIGHT: key = SDLK_RIGHT; mod = KMOD_SHIFT; break;
        case KEY_SR: key = SDLK_UP; mod = KMOD_SHIFT; break;
        case KEY_SF: key = SDLK_DOWN; mod = KMOD_SHIFT; break;
        }
    } else {
        switch (value) {
        case 0: key = SDLK_SPACE; mod = KMOD_CTRL; break;
        case 27: key = SDLK_ESCAPE; break;
        case 127: case 8: key = SDLK_BACKSPACE; break;
        case 9: key = SDLK_TAB; break;
        case 10: case 13: key = SDLK_RETURN; break;
        default:
            if (value >= 1 && value <= 26) {
                key = SDLK_a + value - 1;
                mod = KMOD_CTRL;
            } else if (g_unichar_validate(value) && !g_unichar_iscntrl(value)) {
                event.type = SDL_TEXTINPUT;
                event.text.text[g_unichar_to_utf8(value, event.text.text)] = '\0';
                return true;
            }
        }
    }
    if (key == SDLK_UNKNOWN) return false;
    event.type = SDL_KEYDOWN;
    event.key.keysym.sym = key;
    event.key.keysym.mod = mod;
    return true;
}

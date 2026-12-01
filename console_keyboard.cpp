#include "console_keyboard.hpp"

#include <xkbcommon/xkbcommon.h>

#include <array>
#include <cerrno>
#include <cstring>
#include <linux/input-event-codes.h>
#include <linux/kd.h>
#include <poll.h>
#include <stdexcept>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

namespace {
constexpr int console = STDIN_FILENO;

[[noreturn]] void fail(const char* operation) {
    throw std::runtime_error(std::string(operation) + ": " + std::strerror(errno));
}

SDL_Keycode editor_key(xkb_keysym_t symbol) {
    if (symbol >= XKB_KEY_F1 && symbol <= XKB_KEY_F12)
        return SDLK_F1 + symbol - XKB_KEY_F1;
    if (symbol >= 'A' && symbol <= 'Z') return symbol - 'A' + SDLK_a;
    if (symbol >= 32 && symbol < 127) return symbol;
    switch (symbol) {
    case XKB_KEY_Shift_L: return SDLK_LSHIFT;
    case XKB_KEY_Shift_R: return SDLK_RSHIFT;
    case XKB_KEY_Control_L: return SDLK_LCTRL;
    case XKB_KEY_Control_R: return SDLK_RCTRL;
    case XKB_KEY_Alt_L: return SDLK_LALT;
    case XKB_KEY_Alt_R: return SDLK_RALT;
    case XKB_KEY_Escape: return SDLK_ESCAPE;
    case XKB_KEY_Return: return SDLK_RETURN;
    case XKB_KEY_KP_Enter: return SDLK_KP_ENTER;
    case XKB_KEY_BackSpace: return SDLK_BACKSPACE;
    case XKB_KEY_Tab: case XKB_KEY_ISO_Left_Tab: return SDLK_TAB;
    case XKB_KEY_Delete: case XKB_KEY_KP_Delete: return SDLK_DELETE;
    case XKB_KEY_Left: case XKB_KEY_KP_Left: return SDLK_LEFT;
    case XKB_KEY_Right: case XKB_KEY_KP_Right: return SDLK_RIGHT;
    case XKB_KEY_Up: case XKB_KEY_KP_Up: return SDLK_UP;
    case XKB_KEY_Down: case XKB_KEY_KP_Down: return SDLK_DOWN;
    case XKB_KEY_Home: case XKB_KEY_KP_Home: return SDLK_HOME;
    case XKB_KEY_End: case XKB_KEY_KP_End: return SDLK_END;
    case XKB_KEY_Page_Up: case XKB_KEY_KP_Page_Up: return SDLK_PAGEUP;
    case XKB_KEY_Page_Down: case XKB_KEY_KP_Page_Down: return SDLK_PAGEDOWN;
    default: return SDLK_UNKNOWN;
    }
}
}

struct ConsoleKeyboard::Impl {
    xkb_context* context = nullptr;
    xkb_keymap* keymap = nullptr;
    xkb_state* state = nullptr;
    termios previous_termios{};
    int previous_mode = K_UNICODE;
    bool termios_changed = false;
    bool mode_changed = false;
    bool jis = true;
    std::array<bool, KEY_MAX + 1> held{};
    unsigned extended = 0;
    unsigned high = 0;
    bool released = false;

    ~Impl() {
        if (mode_changed) ioctl(console, KDSKBMODE, previous_mode);
        if (termios_changed) tcsetattr(console, TCSAFLUSH, &previous_termios);
        if (state) xkb_state_unref(state);
        if (keymap) xkb_keymap_unref(keymap);
        if (context) xkb_context_unref(context);
    }

    bool modifier(const char* name) const {
        return xkb_state_mod_name_is_active(state, name, XKB_STATE_MODS_EFFECTIVE) > 0;
    }

    bool decode(unsigned byte, unsigned& code) {
        if (extended) {
            if (!(byte & 0x80)) {
                extended = 0;
                return decode(byte, code);
            }
            if (extended++ == 1) {
                high = byte & 0x7f;
                return false;
            }
            code = (high << 7) | (byte & 0x7f);
            extended = 0;
            return code <= KEY_MAX;
        }
        released = byte & 0x80;
        code = byte & 0x7f;
        if (code) return true;
        extended = 1;
        return false;
    }
};

ConsoleKeyboard::ConsoleKeyboard(bool jis) : impl_(std::make_unique<Impl>()) {
    auto& d = *impl_;
    d.jis = jis;
    d.context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    xkb_rule_names names{"evdev", "pc105", jis ? "jp" : "us", "", ""};
    if (d.context) d.keymap = xkb_keymap_new_from_names(d.context, &names, XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (d.keymap) d.state = xkb_state_new(d.keymap);
    if (!d.state) throw std::runtime_error("Cannot initialize the console keyboard layout");

    if (ioctl(console, KDGKBMODE, &d.previous_mode) < 0) fail("Read console keyboard mode");
    if (tcgetattr(console, &d.previous_termios) < 0) fail("Read console terminal settings");
    auto raw = d.previous_termios;
    cfmakeraw(&raw);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(console, TCSAFLUSH, &raw) < 0) fail("Set raw console input");
    d.termios_changed = true;
    if (ioctl(console, KDSKBMODE, K_MEDIUMRAW) < 0) fail("Set console keyboard keycodes");
    d.mode_changed = true;
}

ConsoleKeyboard::~ConsoleKeyboard() = default;

bool ConsoleKeyboard::wait_event(SDL_Event& event, std::string& typed, int milliseconds) {
    auto& d = *impl_;
    pollfd input{console, POLLIN, 0};
    if (poll(&input, 1, milliseconds) <= 0 || !(input.revents & POLLIN)) return false;
    unsigned char byte = 0;
    unsigned code;
    // Only consume bytes for this event so a VT release does not lose buffered presses.
    do {
        if (read(console, &byte, 1) != 1) return false;
    } while (!d.decode(byte, code));
    const auto keycode = code + 8; // XKB evdev keycodes are offset by eight.
    const auto symbol = xkb_state_key_get_one_sym(d.state, keycode);
    const bool repeat = !d.released && d.held[code];
    if (d.held[code] != !d.released) {
        xkb_state_update_key(d.state, keycode, d.released ? XKB_KEY_UP : XKB_KEY_DOWN);
        d.held[code] = !d.released;
    }
    event.type = d.released ? SDL_KEYUP : SDL_KEYDOWN;
    event.key.state = d.released ? SDL_RELEASED : SDL_PRESSED;
    event.key.timestamp = SDL_GetTicks();
    event.key.repeat = repeat;
    event.key.keysym.sym = editor_key(symbol);
    event.key.keysym.scancode = SDL_SCANCODE_UNKNOWN;
    if (code == KEY_ZENKAKUHANKAKU || (d.jis && code == KEY_GRAVE))
        event.key.keysym.scancode = SDL_SCANCODE_LANG5;
    else if (code == KEY_HENKAN)
        event.key.keysym.scancode = SDL_SCANCODE_INTERNATIONAL4;
    else if (code == KEY_MUHENKAN)
        event.key.keysym.scancode = SDL_SCANCODE_INTERNATIONAL5;

    auto& mod = event.key.keysym.mod;
    if (d.modifier(XKB_MOD_NAME_SHIFT)) mod |= KMOD_SHIFT;
    if (d.modifier(XKB_MOD_NAME_CTRL)) mod |= KMOD_CTRL;
    if (d.modifier(XKB_MOD_NAME_ALT)) mod |= KMOD_ALT;
    if (d.modifier(XKB_MOD_NAME_LOGO)) mod |= KMOD_GUI;
    if (d.modifier(XKB_MOD_NAME_CAPS)) mod |= KMOD_CAPS;
    const auto unicode = xkb_keysym_to_utf32(symbol);
    if (unicode >= 32 && unicode != 127 && !(mod & (KMOD_CTRL | KMOD_ALT | KMOD_GUI))) {
        char utf8[8]{};
        if (xkb_keysym_to_utf8(symbol, utf8, sizeof utf8) > 1) typed = utf8;
    }
    return true;
}

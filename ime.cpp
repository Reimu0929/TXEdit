#include "ime.hpp"

#include <xkbcommon/xkbcommon.h>
#include <cstring>
#include <iostream>
#include <utility>

namespace {
constexpr auto service = "org.freedesktop.portal.Fcitx";
constexpr auto method_path = "/org/freedesktop/portal/inputmethod";
constexpr auto method_interface = "org.fcitx.Fcitx.InputMethod1";
constexpr auto context_interface = "org.fcitx.Fcitx.InputContext1";
constexpr auto controller_service = "org.fcitx.Fcitx5";
constexpr auto controller_path = "/controller";
constexpr auto controller_interface = "org.fcitx.Fcitx.Controller1";

uint32_t keysym(const SDL_KeyboardEvent& event, const std::string& typed) {
    const auto key = event.keysym.sym;
    if (event.keysym.scancode == SDL_SCANCODE_INTERNATIONAL4) return XKB_KEY_Henkan;
    if (event.keysym.scancode == SDL_SCANCODE_INTERNATIONAL5) return XKB_KEY_Muhenkan;
    if (key >= SDLK_F1 && key <= SDLK_F12) return XKB_KEY_F1 + key - SDLK_F1;
    switch (key) {
    case SDLK_ESCAPE: return XKB_KEY_Escape;
    case SDLK_RETURN: return XKB_KEY_Return;
    case SDLK_KP_ENTER: return XKB_KEY_KP_Enter;
    case SDLK_BACKSPACE: return XKB_KEY_BackSpace;
    case SDLK_TAB: return XKB_KEY_Tab;
    case SDLK_DELETE: return XKB_KEY_Delete;
    case SDLK_LEFT: return XKB_KEY_Left;
    case SDLK_RIGHT: return XKB_KEY_Right;
    case SDLK_UP: return XKB_KEY_Up;
    case SDLK_DOWN: return XKB_KEY_Down;
    case SDLK_HOME: return XKB_KEY_Home;
    case SDLK_END: return XKB_KEY_End;
    case SDLK_PAGEUP: return XKB_KEY_Page_Up;
    case SDLK_PAGEDOWN: return XKB_KEY_Page_Down;
    case SDLK_LSHIFT: return XKB_KEY_Shift_L;
    case SDLK_RSHIFT: return XKB_KEY_Shift_R;
    case SDLK_LCTRL: return XKB_KEY_Control_L;
    case SDLK_RCTRL: return XKB_KEY_Control_R;
    case SDLK_LALT: return XKB_KEY_Alt_L;
    case SDLK_RALT: return XKB_KEY_Alt_R;
    default:
        if (!typed.empty()) return xkb_utf32_to_keysym(g_utf8_get_char(typed.c_str()));
        return key >= 32 && key < 127 ? xkb_utf32_to_keysym(key) : XKB_KEY_NoSymbol;
    }
}
}

Ime::Ime(std::function<void(const std::string&)> commit) : commit_(std::move(commit)) {
    if (!g_getenv("DBUS_SESSION_BUS_ADDRESS")) {
        std::cerr << "Fcitx: no session D-Bus address\n";
        return;
    }
    GError* error = nullptr;
    auto* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
    if (!bus) {
        std::cerr << "Fcitx: " << error->message << '\n';
        g_error_free(error);
        return;
    }
    GVariantBuilder arguments;
    g_variant_builder_init(&arguments, G_VARIANT_TYPE("a(ss)"));
    g_variant_builder_add(&arguments, "(ss)", "program", "txedit");
    auto* reply = g_dbus_connection_call_sync(
        bus, service, method_path, method_interface, "CreateInputContext",
        g_variant_new("(a(ss))", &arguments), G_VARIANT_TYPE("(oay)"),
        G_DBUS_CALL_FLAGS_NONE, 750, nullptr, &error);
    if (reply) {
        const char* path = nullptr;
        g_variant_get_child(reply, 0, "&o", &path);
        proxy_ = g_dbus_proxy_new_sync(bus, static_cast<GDBusProxyFlags>(G_DBUS_PROXY_FLAGS_DO_NOT_LOAD_PROPERTIES |
                    G_DBUS_PROXY_FLAGS_DO_NOT_AUTO_START), nullptr,
                    service, path, context_interface, nullptr, &error);
        g_variant_unref(reply);
    }
    g_object_unref(bus);
    if (error) {
        std::cerr << "Fcitx: " << error->message << '\n';
        g_clear_error(&error);
    }
    if (proxy_) {
        g_signal_connect(proxy_, "g-signal", G_CALLBACK(signal), this);
        g_signal_connect(proxy_, "notify::g-name-owner", G_CALLBACK(+[](
            GObject*, GParamSpec*, gpointer data) {
            static_cast<Ime*>(data)->changed = true;
        }), this);
        constexpr guint64 capability = (1ull << 1) | (1ull << 4) | (1ull << 23) | (1ull << 39);
        for (const auto* method : {"SetSupportedCapability", "SetCapability"}) {
            auto* result = g_dbus_proxy_call_sync(proxy_, method,
                g_variant_new("(t)", capability), G_DBUS_CALL_FLAGS_NONE, 500, nullptr, &error);
            if (result) {
                g_variant_unref(result);
            } else {
                std::cerr << "Fcitx: " << method << ": " << error->message << '\n';
                g_clear_error(&error);
            }
        }
        focus(true);
    }
}

Ime::~Ime() {
    if (proxy_) {
        g_signal_handlers_disconnect_by_data(proxy_, this);
        call("DestroyIC");
        g_object_unref(proxy_);
    }
}

bool Ime::available() const {
    if (!proxy_) return false;
    auto* owner = g_dbus_proxy_get_name_owner(proxy_);
    const bool available = owner;
    g_free(owner);
    return available;
}

void Ime::call(const char* method) {
    if (!available()) return;
    auto* reply = g_dbus_proxy_call_sync(proxy_, method, nullptr, G_DBUS_CALL_FLAGS_NONE,
                                        200, nullptr, nullptr);
    if (reply) g_variant_unref(reply);
}

void Ime::focus(bool active) {
    call(active ? "FocusIn" : "FocusOut");
    if (active) refresh_input_method();
}

GVariant* Ime::controller(const char* method, const GVariantType* type) {
    if (!available()) return nullptr;
    return g_dbus_connection_call_sync(g_dbus_proxy_get_connection(proxy_),
        controller_service, controller_path, controller_interface, method, nullptr, type,
        G_DBUS_CALL_FLAGS_NO_AUTO_START, 500, nullptr, nullptr);
}

void Ime::refresh_input_method() {
    auto* reply = controller("CurrentInputMethod", G_VARIANT_TYPE("(s)"));
    if (!reply) return;
    const char* name = nullptr;
    g_variant_get(reply, "(&s)", &name);
    input_method_ = name;
    changed = true;
    g_variant_unref(reply);
}

const char* Ime::input_indicator() const {
    return input_method_ == "mozc" && available() ? "あ" : "A";
}

std::string Ime::toggle() {
    if (!available()) return "Fcitx unavailable";
    call("FocusIn");
    auto* reply = controller("Toggle", G_VARIANT_TYPE_UNIT);
    if (!reply) return "Fcitx toggle failed";
    g_variant_unref(reply);
    refresh_input_method();
    return input_method_.empty() ? "Fcitx has no focused input method" : "Fcitx: " + input_method_;
}

void Ime::reset() {
    call("Reset");
    preedit.clear();
    candidates.clear();
    preedit_cursor = selected = -1;
    changed = true;
}

void Ime::update_preedit(GVariant* value) {
    GVariantIter* segments = nullptr;
    g_variant_get(value, "(a(si)i)", &segments, &preedit_cursor);
    preedit.clear();
    const char* text;
    int flags;
    while (g_variant_iter_next(segments, "(&si)", &text, &flags)) preedit += text;
    g_variant_iter_free(segments);
    changed = true;
}

void Ime::signal(GDBusProxy*, gchar*, gchar* name, GVariant* value, gpointer data) {
    auto& ime = *static_cast<Ime*>(data);
    if (std::strcmp(name, "CurrentIM") == 0 && g_variant_is_of_type(value, G_VARIANT_TYPE("(sss)"))) {
        const char* unique_name = nullptr;
        g_variant_get_child(value, 1, "&s", &unique_name);
        ime.input_method_ = unique_name;
        ime.changed = true;
    } else if (std::strcmp(name, "UpdateFormattedPreedit") == 0 &&
        g_variant_is_of_type(value, G_VARIANT_TYPE("(a(si)i)"))) {
        ime.update_preedit(value);
    } else if (std::strcmp(name, "UpdateClientSideUI") == 0 &&
               g_variant_is_of_type(value, G_VARIANT_TYPE("(a(si)ia(si)a(si)a(ss)iibb)"))) {
        GVariant* list = g_variant_get_child_value(value, 4);
        g_variant_get_child(value, 5, "i", &ime.selected);
        GVariantIter entries;
        g_variant_iter_init(&entries, list);
        ime.candidates.clear();
        const char* label;
        const char* text;
        while (ime.candidates.size() < 10 &&
               g_variant_iter_next(&entries, "(&s&s)", &label, &text))
            ime.candidates.emplace_back(std::string(label) + " " + text);
        g_variant_unref(list);
        ime.changed = true;
    } else if (std::strcmp(name, "CommitString") == 0 &&
               g_variant_is_of_type(value, G_VARIANT_TYPE("(s)"))) {
        const char* text;
        g_variant_get(value, "(&s)", &text);
        ime.commit_(text);
        ime.changed = true;
    }
}

bool Ime::key(const SDL_KeyboardEvent& event, const std::string& typed) {
    if (!available()) return false;
    const auto symbol = keysym(event, typed);
    if (!symbol) return false;
    const auto mod = event.keysym.mod;
    const guint32 state = ((mod & KMOD_SHIFT) ? 1 : 0) |
                          ((mod & KMOD_CAPS) ? 2 : 0) |
                          ((mod & KMOD_CTRL) ? 4 : 0) |
                          ((mod & KMOD_ALT) ? 8 : 0) |
                          ((mod & KMOD_GUI) ? 64 : 0);
    GError* error = nullptr;
    auto* reply = g_dbus_proxy_call_sync(proxy_, "ProcessKeyEventBatch",
        g_variant_new("(uuubu)", static_cast<guint32>(symbol), guint32(0), state,
                      event.type == SDL_KEYUP, event.timestamp),
        G_DBUS_CALL_FLAGS_NONE, 100, nullptr, &error);
    if (!reply) {
        if (!key_error_reported_) std::cerr << "Fcitx: ProcessKeyEventBatch: " << error->message << '\n';
        key_error_reported_ = true;
        g_error_free(error);
        return false;
    }
    key_error_reported_ = false;
    gboolean handled = false;
    GVariantIter* events;
    g_variant_get(reply, "(a(uv)b)", &events, &handled);
    guint32 type;
    GVariant* payload;
    while (g_variant_iter_next(events, "(uv)", &type, &payload)) {
        if (type == 0 && g_variant_is_of_type(payload, G_VARIANT_TYPE_STRING)) {
            commit_(g_variant_get_string(payload, nullptr));
            changed = true;
        } else if (type == 1 && g_variant_is_of_type(payload, G_VARIANT_TYPE("(a(si)i)"))) {
            update_preedit(payload);
        }
        g_variant_unref(payload);
    }
    g_variant_iter_free(events);
    g_variant_unref(reply);
    return handled;
}

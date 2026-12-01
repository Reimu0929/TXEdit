#include "fcitx.hpp"

#include <gio/gio.h>
#include <cerrno>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unistd.h>
#include <vector>

namespace {
constexpr auto service = "org.fcitx.Fcitx5";
constexpr auto portal = "org.freedesktop.portal.Fcitx";
constexpr auto group = "TXEdit-Mozc";
using Reply = std::unique_ptr<GVariant, decltype(&g_variant_unref)>;
using Bus = std::unique_ptr<GDBusConnection, decltype(&g_object_unref)>;

std::string error_message(GError* error) {
    std::string message = error->message;
    g_error_free(error);
    return message;
}

Bus session_bus() {
    if (!g_getenv("DBUS_SESSION_BUS_ADDRESS"))
        throw std::runtime_error("D-Bus session unavailable. Install dbus if dbus-run-session is missing.");
    GError* error = nullptr;
    auto* bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, &error);
    if (!bus) throw std::runtime_error(error_message(error));
    return Bus(bus, g_object_unref);
}

bool name_owned(GDBusConnection* bus, const char* name) {
    Reply reply(g_dbus_connection_call_sync(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
        "org.freedesktop.DBus", "NameHasOwner", g_variant_new("(s)", name), G_VARIANT_TYPE("(b)"),
        G_DBUS_CALL_FLAGS_NO_AUTO_START, 350, nullptr, nullptr), g_variant_unref);
    gboolean owned = FALSE;
    if (reply) g_variant_get(reply.get(), "(b)", &owned);
    return owned;
}

Reply controller(GDBusConnection* bus, const char* method, GVariant* args, const GVariantType* type) {
    GError* error = nullptr;
    Reply reply(g_dbus_connection_call_sync(bus, service, "/controller", "org.fcitx.Fcitx.Controller1",
        method, args, type, G_DBUS_CALL_FLAGS_NO_AUTO_START, 1500, nullptr, &error), g_variant_unref);
    if (!reply) throw std::runtime_error(std::string(method) + ": " + error_message(error));
    return reply;
}

std::string current_group(GDBusConnection* bus) {
    const auto reply = controller(bus, "CurrentInputMethodGroup", nullptr, G_VARIANT_TYPE("(s)"));
    const char* name;
    g_variant_get(reply.get(), "(&s)", &name);
    return name;
}

bool has_mozc(GDBusConnection* bus, const char* name) {
    const auto reply = controller(bus, "InputMethodGroupInfo", g_variant_new("(s)", name),
                                  G_VARIANT_TYPE("(sa(ss))"));
    Reply methods(g_variant_get_child_value(reply.get(), 1), g_variant_unref);
    GVariantIter iter;
    g_variant_iter_init(&iter, methods.get());
    const char* method;
    const char* layout;
    while (g_variant_iter_next(&iter, "(&s&s)", &method, &layout))
        if (std::string_view(method) == "mozc") return true;
    return false;
}
}

void prepare_fcitx_session(char** argv) {
    const auto* address = g_getenv("DBUS_SESSION_BUS_ADDRESS");
    if (address && *address) return;

    // A text login can have a user bus even when the shell lacks its address.
    const auto* runtime = g_get_user_runtime_dir();
    const std::string socket = std::string(runtime) + "/bus";
    if (g_file_test(socket.c_str(), G_FILE_TEST_EXISTS)) {
        std::unique_ptr<gchar, decltype(&g_free)> escaped(g_dbus_address_escape_value(socket.c_str()), g_free);
        const auto candidate = std::string("unix:path=") + escaped.get();
        Bus bus(g_dbus_connection_new_for_address_sync(candidate.c_str(),
            static_cast<GDBusConnectionFlags>(G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
                G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION), nullptr, nullptr, nullptr), g_object_unref);
        if (bus) {
            g_setenv("DBUS_SESSION_BUS_ADDRESS", candidate.c_str(), TRUE);
            return;
        }
    }

    std::vector<char*> args;
    char runner[] = "dbus-run-session";
    char separator[] = "--";
    char executable[] = "/proc/self/exe";
    // Resolve the executable before exec so dbus-run-session can launch TXEdit itself.
    std::unique_ptr<gchar, decltype(&g_free)> path(g_file_read_link(executable, nullptr), g_free);
    args.insert(args.end(), {runner, separator, path ? path.get() : argv[0]});
    for (auto** arg = argv + 1; *arg; ++arg) args.push_back(*arg);
    args.push_back(nullptr);
    execvp(runner, args.data());
    std::cerr << "Fcitx: dbus-run-session: " << g_strerror(errno) << '\n';
}

void start_fcitx() {
    const auto bus = session_bus();
    if (!name_owned(bus.get(), service) && !name_owned(bus.get(), portal)) {
        char program[] = "fcitx5";
        char daemon[] = "-d";
        char* args[] = {program, daemon, nullptr};
        GError* error = nullptr;
        if (!g_spawn_async(nullptr, args, nullptr, static_cast<GSpawnFlags>(G_SPAWN_SEARCH_PATH |
                G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL), nullptr, nullptr,
                nullptr, &error))
            throw std::runtime_error("Unable to start fcitx5. " + error_message(error));
    }

    const auto deadline = g_get_monotonic_time() + 3 * G_TIME_SPAN_SECOND;
    do {
        if (name_owned(bus.get(), portal) && name_owned(bus.get(), service)) return;
        g_usleep(50 * G_TIME_SPAN_MILLISECOND);
    } while (g_get_monotonic_time() < deadline);
    throw std::runtime_error("Fcitx did not become ready on the session D-Bus");
}

void configure_mozc() {
    start_fcitx();
    const auto bus = session_bus();
    if (has_mozc(bus.get(), current_group(bus.get()).c_str())) return;

    const auto available = controller(bus.get(), "AvailableInputMethods", nullptr, G_VARIANT_TYPE("(a(ssssssb))"));
    Reply entries(g_variant_get_child_value(available.get(), 0), g_variant_unref);
    bool found = false;
    for (gsize i = 0; i < g_variant_n_children(entries.get()); ++i) {
        Reply entry(g_variant_get_child_value(entries.get(), i), g_variant_unref);
        const char* method;
        g_variant_get_child(entry.get(), 0, "&s", &method);
        if (std::string_view(method) == "mozc") {
            found = true;
            break;
        }
    }
    if (!found)
        throw std::runtime_error("Mozc is unavailable. Install fcitx5-mozc and start a new Fcitx session.");

    const auto groups = controller(bus.get(), "InputMethodGroups", nullptr, G_VARIANT_TYPE("(as)"));
    Reply names(g_variant_get_child_value(groups.get(), 0), g_variant_unref);
    GVariantIter iter;
    g_variant_iter_init(&iter, names.get());
    const char* name;
    bool exists = false;
    while (g_variant_iter_next(&iter, "&s", &name))
        if (std::string_view(name) == group) exists = true;
    if (!exists) controller(bus.get(), "AddInputMethodGroup", g_variant_new("(s)", group), G_VARIANT_TYPE_UNIT);
    if (!has_mozc(bus.get(), group)) {
        auto info = controller(bus.get(), "InputMethodGroupInfo", g_variant_new("(s)", group),
                               G_VARIANT_TYPE("(sa(ss))"));
        const char* layout;
        g_variant_get_child(info.get(), 0, "&s", &layout);
        Reply methods(g_variant_get_child_value(info.get(), 1), g_variant_unref);
        GVariantBuilder updated;
        g_variant_builder_init(&updated, G_VARIANT_TYPE("a(ss)"));
        GVariantIter items;
        g_variant_iter_init(&items, methods.get());
        const char* method;
        const char* item_layout;
        if (!exists || !g_variant_n_children(methods.get())) {
            layout = "us";
            g_variant_builder_add(&updated, "(ss)", "keyboard-us", "");
        } else {
            while (g_variant_iter_next(&items, "(&s&s)", &method, &item_layout))
                g_variant_builder_add(&updated, "(ss)", method, item_layout);
        }
        g_variant_builder_add(&updated, "(ss)", "mozc", "");
        controller(bus.get(), "SetInputMethodGroupInfo", g_variant_new("(ssa(ss))", group, layout, &updated),
                   G_VARIANT_TYPE_UNIT);
    }
    controller(bus.get(), "SwitchInputMethodGroup", g_variant_new("(s)", group), G_VARIANT_TYPE_UNIT);
    if (current_group(bus.get()) != group || !has_mozc(bus.get(), group))
        throw std::runtime_error("Unable to select the TXEdit-Mozc input group");
}

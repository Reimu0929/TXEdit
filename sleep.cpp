#include "sleep.hpp"

#include <gio/gunixfdlist.h>
#include <iostream>
#include <unistd.h>
#include <utility>

namespace {
constexpr auto service = "org.freedesktop.login1";
constexpr auto path = "/org/freedesktop/login1";
constexpr auto interface = "org.freedesktop.login1.Manager";
}

SleepMonitor::SleepMonitor(std::function<void(bool)> notify) : notify_(std::move(notify)) {
    bus_ = g_bus_get_sync(G_BUS_TYPE_SYSTEM, nullptr, nullptr);
    if (!bus_) {
        std::cerr << "logind: system bus unavailable\n";
        return;
    }
    subscription_ = g_dbus_connection_signal_subscribe(bus_, service, interface, "PrepareForSleep",
        path, nullptr, G_DBUS_SIGNAL_FLAGS_NONE,
        [](GDBusConnection*, const gchar*, const gchar*, const gchar*, const gchar*,
           GVariant* value, gpointer data) {
            if (!g_variant_is_of_type(value, G_VARIANT_TYPE("(b)"))) return;
            gboolean sleeping = false;
            g_variant_get(value, "(b)", &sleeping);
            static_cast<SleepMonitor*>(data)->notify_(sleeping);
        }, this, nullptr);
    acquire();
}

SleepMonitor::~SleepMonitor() {
    release();
    if (bus_) {
        g_dbus_connection_signal_unsubscribe(bus_, subscription_);
        g_object_unref(bus_);
    }
}

void SleepMonitor::acquire() {
    if (!bus_ || delay_ >= 0) return;
    GUnixFDList* descriptors = nullptr;
    auto* result = g_dbus_connection_call_with_unix_fd_list_sync(
        bus_, service, path, interface, "Inhibit",
        g_variant_new("(ssss)", "sleep", "TXEdit", "Save document recovery data", "delay"),
        G_VARIANT_TYPE("(h)"), G_DBUS_CALL_FLAGS_NONE, 1000, nullptr, &descriptors, nullptr, nullptr);
    if (result) {
        gint index;
        g_variant_get(result, "(h)", &index);
        if (descriptors) delay_ = g_unix_fd_list_get(descriptors, index, nullptr);
        g_variant_unref(result);
    }
    if (descriptors) g_object_unref(descriptors);
    if (delay_ < 0) std::cerr << "logind: sleep delay inhibitor unavailable\n";
}

void SleepMonitor::release() {
    if (delay_ < 0) return;
    close(delay_);
    delay_ = -1;
}

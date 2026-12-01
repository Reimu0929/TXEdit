#pragma once

#include <gio/gio.h>
#include <functional>

class SleepMonitor {
public:
    explicit SleepMonitor(std::function<void(bool)> notify);
    ~SleepMonitor();
    SleepMonitor(const SleepMonitor&) = delete;
    void acquire();
    void release();

private:
    GDBusConnection* bus_ = nullptr;
    guint subscription_ = 0;
    int delay_ = -1;
    std::function<void(bool)> notify_;
};

#pragma once

#include <cstdint>
#include <memory>

class Rgb565Scanout {
public:
    explicit Rgb565Scanout(const char* device = "/dev/dri/card0");
    ~Rgb565Scanout();
    Rgb565Scanout(const Rgb565Scanout&) = delete;
    int width() const;
    int height() const;
    int pitch() const;
    uint32_t crtc() const;
    void* pixels() const;
    void show();
    void restore();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

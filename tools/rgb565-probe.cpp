#include "scanout.hpp"

#include <csignal>
#include <iostream>
#include <poll.h>

namespace {
volatile std::sig_atomic_t interrupted = 0;
void stop(int) { interrupted = 1; }
}

int main(int argc, char** argv) {
    if (argc > 2) {
        std::cerr << "Usage: txedit-rgb565-probe [/dev/dri/card0]\n";
        return 2;
    }
    std::signal(SIGINT, stop);
    std::signal(SIGTERM, stop);
    std::signal(SIGHUP, stop);
    try {
        Rgb565Scanout probe(argc == 2 ? argv[1] : "/dev/dri/card0");
        constexpr uint16_t bars[]{0xffff, 0xf800, 0x07e0, 0x001f, 0x0000};
        for (int y = 0; y < probe.height(); ++y) {
            auto* row = reinterpret_cast<uint16_t*>(static_cast<char*>(probe.pixels()) + y * probe.pitch());
            for (int x = 0; x < probe.width(); ++x) row[x] = bars[x * 5 / probe.width()];
        }
        if (interrupted) return 1;
        std::cerr << "Testing CRTC " << probe.crtc() << " at " << probe.width() << 'x'
                  << probe.height() << " RG16 for 5 seconds\n";
        probe.show();
        if (!interrupted) poll(nullptr, 0, 5000);
        probe.restore();
        std::cerr << "Original scanout restored\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "RGB565 probe: " << error.what() << '\n';
        return 1;
    }
}

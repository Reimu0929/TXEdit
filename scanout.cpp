#include <drm.h>
#include <drm_fourcc.h>
#include <drm_mode.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#include <cerrno>
#include "scanout.hpp"
#include <linux/kd.h>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <linux/vt.h>
#include <fcntl.h>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <sys/mman.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace {
[[noreturn]] void fail(const char* operation) {
    throw std::runtime_error(std::string(operation) + ": " + std::strerror(errno));
}

template <typename T, void (*Free)(T*)>
using DrmPointer = std::unique_ptr<T, decltype(Free)>;

}

struct Rgb565Scanout::Impl {
    int fd = -1;
    drm_mode_create_dumb buffer{};
    void* pixels = MAP_FAILED;
    uint32_t framebuffer = 0;
    uint32_t connector = 0;
    DrmPointer<drmModeCrtc, drmModeFreeCrtc> original{nullptr, drmModeFreeCrtc};
    bool active = false;

    int previous_mode = KD_TEXT;
    bool graphics = false;

    ~Impl() {
        if (active && !restore())
            std::cerr << "Could not restore the original CRTC: " << std::strerror(errno) << '\n';
        if (pixels != MAP_FAILED) munmap(pixels, buffer.size);
        if (framebuffer && !active) drmModeRmFB(fd, framebuffer);
        if (buffer.handle && !active) {
            drm_mode_destroy_dumb destroy{};
            destroy.handle = buffer.handle;
            drmIoctl(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
        }
        if (fd >= 0) close(fd);
        if (graphics && ioctl(STDIN_FILENO, KDSETMODE, previous_mode) < 0)
            std::cerr << "Cannot restore console mode: " << std::strerror(errno) << '\n';
    }

    bool restore() {
        if (drmModeSetCrtc(fd, original->crtc_id, original->buffer_id, original->x,
                           original->y, &connector, 1, &original->mode) < 0) return false;
        active = false;
        return true;
    }

    void select_panel() {
        DrmPointer<drmModeRes, drmModeFreeResources> resources(drmModeGetResources(fd), drmModeFreeResources);
        if (!resources) fail("Read DRM resources");
        for (int i = 0; i < resources->count_connectors; ++i) {
            DrmPointer<drmModeConnector, drmModeFreeConnector>
                output(drmModeGetConnector(fd, resources->connectors[i]), drmModeFreeConnector);
            if (!output || output->connection != DRM_MODE_CONNECTED || !output->encoder_id ||
                (output->connector_type != DRM_MODE_CONNECTOR_LVDS &&
                 output->connector_type != DRM_MODE_CONNECTOR_eDP &&
                 output->connector_type != DRM_MODE_CONNECTOR_DSI)) continue;
            DrmPointer<drmModeEncoder, drmModeFreeEncoder>
                encoder(drmModeGetEncoder(fd, output->encoder_id), drmModeFreeEncoder);
            if (!encoder || !encoder->crtc_id) continue;
            original.reset(drmModeGetCrtc(fd, encoder->crtc_id));
            if (!original || !original->mode_valid || !original->buffer_id) continue;
            for (int j = 0; j < resources->count_connectors; ++j) {
                if (j == i) continue;
                DrmPointer<drmModeConnector, drmModeFreeConnector>
                    other(drmModeGetConnector(fd, resources->connectors[j]), drmModeFreeConnector);
                if (!other || !other->encoder_id) continue;
                DrmPointer<drmModeEncoder, drmModeFreeEncoder>
                    mirror(drmModeGetEncoder(fd, other->encoder_id), drmModeFreeEncoder);
                if (mirror && mirror->crtc_id == original->crtc_id)
                    throw std::runtime_error("A second connector shares the panel CRTC");
            }
            connector = output->connector_id;
            return;
        }
        throw std::runtime_error("No active internal panel with a restorable framebuffer");
    }

    void allocate() {
        buffer.width = original->mode.hdisplay;
        buffer.height = original->mode.vdisplay;
        buffer.bpp = 16;
        if (drmIoctl(fd, DRM_IOCTL_MODE_CREATE_DUMB, &buffer) < 0) fail("Create 16-bit dumb buffer");

        uint32_t handles[4]{buffer.handle};
        uint32_t pitches[4]{buffer.pitch};
        uint32_t offsets[4]{};
        if (drmModeAddFB2(fd, buffer.width, buffer.height, DRM_FORMAT_RGB565,
                          handles, pitches, offsets, &framebuffer, 0) < 0) fail("Register RGB565 (RG16)");
        drm_mode_map_dumb mapping{};
        mapping.handle = buffer.handle;
        if (drmIoctl(fd, DRM_IOCTL_MODE_MAP_DUMB, &mapping) < 0) fail("Get buffer map offset");
        pixels = mmap(nullptr, buffer.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, mapping.offset);
        if (pixels == MAP_FAILED) fail("Map buffer");

    }

    void show() {
        if (active) return;
        if (ioctl(STDIN_FILENO, KDGETMODE, &previous_mode) < 0) fail("Read console mode");
        if (ioctl(STDIN_FILENO, KDSETMODE, KD_GRAPHICS) < 0) fail("Set graphics console mode");
        graphics = true;
        if (drmModeSetCrtc(fd, original->crtc_id, framebuffer, 0, 0,
                           &connector, 1, &original->mode) < 0) fail("Set RGB565 scanout");
        active = true;
    }
};

Rgb565Scanout::Rgb565Scanout(const char* device) : impl_(std::make_unique<Impl>()) {
    const char* tty = ttyname(STDIN_FILENO);
    const auto vt = tty && std::strncmp(tty, "/dev/tty", 8) == 0 ? std::atoi(tty + 8) : 0;
    vt_stat state{};
    if (!vt || ioctl(STDIN_FILENO, VT_GETSTATE, &state) < 0 || vt != state.v_active) {
        throw std::runtime_error("Run from the active physical console");
    }
    impl_->fd = open(device, O_RDWR | O_CLOEXEC);
    if (impl_->fd < 0) fail("Open DRM device");
    if (!drmIsMaster(impl_->fd) && drmSetMaster(impl_->fd) < 0) fail("Acquire DRM master");
    impl_->select_panel();
    impl_->allocate();
}

Rgb565Scanout::~Rgb565Scanout() = default;
int Rgb565Scanout::width() const { return impl_->buffer.width; }
int Rgb565Scanout::height() const { return impl_->buffer.height; }
int Rgb565Scanout::pitch() const { return impl_->buffer.pitch; }
uint32_t Rgb565Scanout::crtc() const { return impl_->original->crtc_id; }
void* Rgb565Scanout::pixels() const { return impl_->pixels; }
void Rgb565Scanout::show() { impl_->show(); }

void Rgb565Scanout::restore() {
    if (impl_->active && !impl_->restore()) fail("Restore original scanout");
    if (impl_->graphics && ioctl(STDIN_FILENO, KDSETMODE, impl_->previous_mode) < 0)
        fail("Restore console mode");
    impl_->graphics = false;
}

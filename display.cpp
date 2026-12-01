#include "display.hpp"
#include "terminal.hpp"
#include "scanout.hpp"
#include "console_keyboard.hpp"

#include <SDL_syswm.h>
#include <glib.h>
#include <xf86drm.h>
#include <xf86drmMode.h>
#ifdef TXEDIT_FREETYPE
#include <ft2build.h>
#include FT_FREETYPE_H
#else
#include <SDL_test_font.h>
#endif
#include <algorithm>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace {
template <typename T, void (*Destroy)(T*)>
using Owned = std::unique_ptr<T, decltype(Destroy)>;

void check(int result) {
    if (result < 0) throw std::runtime_error(SDL_GetError());
}
}

struct EditorDisplay::Impl {
    std::unique_ptr<TerminalDisplay> terminal;
    std::unique_ptr<TerminalDisplay> direct_input;
    std::unique_ptr<ConsoleKeyboard> keyboard;
    std::unique_ptr<Rgb565Scanout> direct;
    Owned<SDL_Window, SDL_DestroyWindow> window{nullptr, SDL_DestroyWindow};
    Owned<SDL_Renderer, SDL_DestroyRenderer> output{nullptr, SDL_DestroyRenderer};
    Owned<SDL_Surface, SDL_FreeSurface> surface{nullptr, SDL_FreeSurface};
    Owned<SDL_Renderer, SDL_DestroyRenderer> software{nullptr, SDL_DestroyRenderer};
    Owned<SDL_Texture, SDL_DestroyTexture> frame{nullptr, SDL_DestroyTexture};
    SDL_Renderer* target = nullptr;
    int w = 1024;
    int h = 600;
    int px = 24;
#ifdef TXEDIT_FREETYPE
    struct Font {
        FT_Library library = nullptr;
        FT_Face face = nullptr;
        ~Font() {
            if (face) FT_Done_Face(face);
            if (library) FT_Done_FreeType(library);
        }
    } font;
    struct Glyph {
        Owned<SDL_Texture, SDL_DestroyTexture> texture{nullptr, SDL_DestroyTexture};
        int x = 0, y = 0, w = 0, h = 0, advance = 0;
    };
    std::unordered_map<gunichar, Glyph> atlas;

    const Glyph& glyph(gunichar code) {
        const auto found = atlas.find(code);
        if (found != atlas.end()) return found->second;
        if (atlas.size() >= 768) atlas.clear();
        Glyph result;
        if (FT_Load_Char(font.face, code, FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL))
            return atlas.emplace(code, std::move(result)).first->second;
        const auto& slot = *font.face->glyph;
        result.x = slot.bitmap_left;
        result.y = slot.bitmap_top;
        result.w = slot.bitmap.width;
        result.h = slot.bitmap.rows;
        result.advance = slot.advance.x >> 6;
        if (result.w && result.h && slot.bitmap.pixel_mode == FT_PIXEL_MODE_GRAY) {
            result.texture.reset(SDL_CreateTexture(target, SDL_PIXELFORMAT_ARGB8888,
                                                   SDL_TEXTUREACCESS_STATIC, result.w, result.h));
            if (!result.texture) throw std::runtime_error(SDL_GetError());
            std::vector<Uint32> pixels(result.w * result.h);
            for (int row = 0; row < result.h; ++row) {
                const auto* src = slot.bitmap.buffer + row * slot.bitmap.pitch;
                for (int column = 0; column < result.w; ++column)
                    pixels[row * result.w + column] = (Uint32(src[column]) << 24) | 0xffffff;
            }
            check(SDL_UpdateTexture(result.texture.get(), nullptr, pixels.data(), result.w * 4));
            check(SDL_SetTextureBlendMode(result.texture.get(), SDL_BLENDMODE_BLEND));
        }
        return atlas.emplace(code, std::move(result)).first->second;
    }
#endif
};

EditorDisplay::EditorDisplay(bool cpu, bool smoke, bool desktop, bool terminal, bool rgb565, bool jis, const std::string& font, int pixels)
    : impl_(std::make_unique<Impl>()) {
    auto& d = *impl_;
    d.px = pixels;
    if (terminal) {
        d.terminal = std::make_unique<TerminalDisplay>();
        return;
    }
    if (rgb565) {
        d.direct = std::make_unique<Rgb565Scanout>();
        try {
            d.keyboard = std::make_unique<ConsoleKeyboard>(jis);
        } catch (const std::exception& error) {
            std::cerr << "Console keyboard: " << error.what() << "; using terminal input\n";
            d.direct_input = std::make_unique<TerminalDisplay>();
        }
        d.w = d.direct->width();
        d.h = d.direct->height();
        d.surface.reset(SDL_CreateRGBSurfaceWithFormat(0, d.w, d.h, 16, SDL_PIXELFORMAT_RGB565));
        if (!d.surface) throw std::runtime_error(SDL_GetError());
        d.software.reset(SDL_CreateSoftwareRenderer(d.surface.get()));
        if (!d.software) throw std::runtime_error(SDL_GetError());
        d.target = d.software.get();
    } else {
        const auto flags = smoke ? SDL_WINDOW_HIDDEN : desktop ? SDL_WINDOW_SHOWN : SDL_WINDOW_FULLSCREEN_DESKTOP;
        d.window.reset(SDL_CreateWindow("TXEdit", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                        d.w, d.h, flags));
        if (!d.window) throw std::runtime_error(SDL_GetError());

        int index = -1;
        for (int i = 0; i < SDL_GetNumRenderDrivers(); ++i) {
            SDL_RendererInfo info{};
            if (SDL_GetRenderDriverInfo(i, &info) == 0 &&
                std::string_view(info.name) == ((smoke || desktop) ? "software" : "opengles2")) {
                index = i;
                break;
            }
        }
        if (index < 0) throw std::runtime_error("Required SDL renderer is unavailable");
        d.output.reset(SDL_CreateRenderer(d.window.get(), index, 0));
        if (!d.output) throw std::runtime_error(SDL_GetError());
        check(SDL_GetRendererOutputSize(d.output.get(), &d.w, &d.h));
        d.target = d.output.get();
        if (cpu) {
            d.surface.reset(SDL_CreateRGBSurfaceWithFormat(0, d.w, d.h, 16, SDL_PIXELFORMAT_RGB565));
            if (!d.surface) throw std::runtime_error(SDL_GetError());
            d.software.reset(SDL_CreateSoftwareRenderer(d.surface.get()));
            if (!d.software) throw std::runtime_error(SDL_GetError());
            d.frame.reset(SDL_CreateTexture(d.output.get(), SDL_PIXELFORMAT_RGB565,
                                            SDL_TEXTUREACCESS_STREAMING, d.w, d.h));
            if (!d.frame) throw std::runtime_error(SDL_GetError());
            d.target = d.software.get();
        }
    }
#ifdef TXEDIT_FREETYPE
    if (FT_Init_FreeType(&d.font.library) ||
        FT_New_Face(d.font.library, font.c_str(), 0, &d.font.face) ||
        FT_Set_Pixel_Sizes(d.font.face, 0, pixels))
        throw std::runtime_error("Cannot load font: " + font);
#else
    (void)font;
#endif
}

EditorDisplay::~EditorDisplay() {
#ifndef TXEDIT_FREETYPE
    SDLTest_CleanupTextDrawing();
#endif
}

void EditorDisplay::set_pixels(int pixels) {
#ifdef TXEDIT_FREETYPE
    if (FT_Set_Pixel_Sizes(impl_->font.face, 0, pixels))
        throw std::runtime_error("Cannot change font size");
    impl_->atlas.clear();
#endif
    impl_->px = pixels;
}

void EditorDisplay::clip(const SDL_Rect* region) {
    if (impl_->terminal) return impl_->terminal->clip(region);
    check(SDL_RenderSetClipRect(impl_->target, region));
}

int EditorDisplay::width() const { return impl_->terminal ? impl_->terminal->width() : impl_->w; }
int EditorDisplay::height() const { return impl_->terminal ? impl_->terminal->height() : impl_->h; }
int EditorDisplay::line_height() const { return impl_->terminal ? 1 : impl_->px * 3 / 2; }

void EditorDisplay::begin() {
    if (impl_->terminal) return impl_->terminal->begin();
    check(SDL_SetRenderDrawColor(impl_->target, 22, 26, 31, 255));
    check(SDL_RenderClear(impl_->target));
}

void EditorDisplay::rectangle(int x, int y, int w, int h, SDL_Color color) {
    if (w <= 0 || h <= 0) return;
    SDL_Rect box{x, y, w, h};
    if (impl_->terminal) return impl_->terminal->rectangle(box);
    check(SDL_SetRenderDrawColor(impl_->target, color.r, color.g, color.b, color.a));
    check(SDL_RenderFillRect(impl_->target, &box));
}

int EditorDisplay::text(int x, int y, std::string_view value, SDL_Color color) {
    if (impl_->terminal) return impl_->terminal->text(x, y, value);
    const auto start = x;
    auto& d = *impl_;
#ifdef TXEDIT_FREETYPE
    const auto baseline = y + (d.font.face->size->metrics.ascender >> 6);
#endif
    for (size_t i = 0; i < value.size() && (y < 0 || x < width());) {
        const auto* p = value.data() + i;
        const auto code = g_utf8_get_char_validated(p, value.size() - i);
        const bool invalid = code == gunichar(-1) || code == gunichar(-2);
        i += invalid ? 1 : g_utf8_next_char(p) - p;
        const auto printable = invalid ? gunichar(0xfffd) : code;
#ifdef TXEDIT_FREETYPE
        const auto& glyph = d.glyph(printable == '\t' ? ' ' : printable);
        if (y >= 0 && glyph.texture && x + glyph.x + glyph.w > 0) {
            SDL_Rect box{x + glyph.x, baseline - glyph.y, glyph.w, glyph.h};
            check(SDL_SetTextureColorMod(glyph.texture.get(), color.r, color.g, color.b));
            check(SDL_RenderCopy(d.target, glyph.texture.get(), nullptr, &box));
        }
        x += glyph.advance * (printable == '\t' ? 4 : 1);
#else
        if (y >= 0 && x + 8 > 0) {
            check(SDL_SetRenderDrawColor(d.target, color.r, color.g, color.b, color.a));
            SDLTest_DrawCharacter(d.target, x, y + 8, printable < 128 ? printable : '?');
        }
        x += printable == '\t' ? 32 : 8;
#endif
    }
    return x - start;
}

int EditorDisplay::measure(std::string_view value) { return text(0, -1, value, {}); }

void EditorDisplay::caret(int x, int y) {
    if (impl_->terminal) impl_->terminal->caret(x, y);
}

bool EditorDisplay::physical_keys() const { return bool(impl_->keyboard); }

bool EditorDisplay::wait_event(SDL_Event& event, std::string& typed, int milliseconds) {
    if (impl_->keyboard) {
        if (SDL_PollEvent(&event)) return true;
        return impl_->keyboard->wait_event(event, typed, milliseconds);
    }
    if (impl_->terminal) return impl_->terminal->wait_event(event, milliseconds);
    if (impl_->direct_input) {
        if (SDL_PollEvent(&event)) return true;
        if (!impl_->direct_input->wait_event(event, milliseconds)) return false;
        if (event.type == SDL_KEYDOWN) event.key.timestamp = SDL_GetTicks();
        return true;
    }
    return SDL_WaitEventTimeout(&event, milliseconds);
}

void EditorDisplay::present() {
    if (impl_->terminal) return impl_->terminal->present();
    auto& d = *impl_;
    if (d.direct) {
        SDL_RenderPresent(d.software.get());
        for (int y = 0; y < d.h; ++y) {
            auto* destination = static_cast<char*>(d.direct->pixels()) + y * d.direct->pitch();
            const auto* source = static_cast<const char*>(d.surface->pixels) + y * d.surface->pitch;
            std::memcpy(destination, source, d.w * sizeof(uint16_t));
        }
        d.direct->show();
        return;
    }
    if (d.software) {
        SDL_RenderPresent(d.software.get());
        check(SDL_UpdateTexture(d.frame.get(), nullptr, d.surface->pixels, d.surface->pitch));
        check(SDL_RenderCopy(d.output.get(), d.frame.get(), nullptr, nullptr));
    }
    SDL_RenderPresent(d.output.get());
}

void EditorDisplay::report_scanout() const {
    if (impl_->direct) {
        std::cerr << "DRM CRTC " << impl_->direct->crtc() << " framebuffer "
                  << width() << 'x' << height() << " RG16\n";
        return;
    }
#ifdef SDL_VIDEO_DRIVER_KMSDRM
    SDL_SysWMinfo info{};
    SDL_VERSION(&info.version);
    if (SDL_GetWindowWMInfo(impl_->window.get(), &info) && info.subsystem == SDL_SYSWM_KMSDRM) {
        const auto fd = info.info.kmsdrm.drm_fd;
        std::unique_ptr<drmModeRes, decltype(&drmModeFreeResources)>
            resources(drmModeGetResources(fd), drmModeFreeResources);
        if (resources) {
            for (int i = 0; i < resources->count_crtcs; ++i) {
                std::unique_ptr<drmModeCrtc, decltype(&drmModeFreeCrtc)>
                    crtc(drmModeGetCrtc(fd, resources->crtcs[i]), drmModeFreeCrtc);
                if (!crtc || !crtc->mode_valid || !crtc->buffer_id) continue;
                std::unique_ptr<drmModeFB2, decltype(&drmModeFreeFB2)>
                    fb(drmModeGetFB2(fd, crtc->buffer_id), drmModeFreeFB2);
                if (!fb) continue;
                char format[5]{};
                for (unsigned j = 0; j < 4; ++j) format[j] = (fb->pixel_format >> (8 * j)) & 0xff;
                std::cerr << "DRM CRTC " << crtc->crtc_id << " framebuffer "
                          << fb->width << 'x' << fb->height << ' ' << format << '\n';
                // GETFB2 returns owned GEM handles. Close each distinct handle.
                for (unsigned j = 0; j < 4 && fb->handles[j]; ++j)
                    if (std::find(fb->handles, fb->handles + j, fb->handles[j]) == fb->handles + j)
                        { struct drm_gem_close handle{}; handle.handle = fb->handles[j]; drmIoctl(fd, DRM_IOCTL_GEM_CLOSE, &handle); }
                return;
            }
        }
    }
#endif
    std::cerr << "DRM scanout format unavailable\n";
}

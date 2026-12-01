#pragma once

#include <SDL.h>
#include <memory>
#include <string>
#include <string_view>

class EditorDisplay {
public:
    EditorDisplay(bool cpu, bool smoke, bool desktop, bool terminal, bool rgb565, bool jis, const std::string& font, int pixels);
    ~EditorDisplay();
    EditorDisplay(const EditorDisplay&) = delete;
    void begin();
    void rectangle(int x, int y, int w, int h, SDL_Color color);
    int text(int x, int y, std::string_view text, SDL_Color color);
    int measure(std::string_view text);
    void present();
    void caret(int x, int y);
    bool wait_event(SDL_Event& event, std::string& typed, int milliseconds);
    bool physical_keys() const;
    void clip(const SDL_Rect* region);
    void set_pixels(int pixels);
    void report_scanout() const;
    int width() const;
    int height() const;
    int line_height() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

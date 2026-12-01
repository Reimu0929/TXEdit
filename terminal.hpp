#pragma once

#include <SDL.h>
#include <string_view>

class TerminalDisplay {
public:
    TerminalDisplay();
    ~TerminalDisplay();
    TerminalDisplay(const TerminalDisplay&) = delete;
    int width() const;
    int height() const;
    void begin();
    void clip(const SDL_Rect* region);
    void rectangle(SDL_Rect box);
    int text(int x, int y, std::string_view value);
    void caret(int x, int y);
    void present();
    bool wait_event(SDL_Event& event, int milliseconds);

private:
    SDL_Rect region_{};
    int cursor_x_ = -1;
    int cursor_y_ = -1;
};

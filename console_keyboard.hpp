#pragma once

#include <SDL.h>
#include <memory>
#include <string>

class ConsoleKeyboard {
public:
    explicit ConsoleKeyboard(bool jis);
    ~ConsoleKeyboard();
    ConsoleKeyboard(const ConsoleKeyboard&) = delete;
    bool wait_event(SDL_Event& event, std::string& typed, int milliseconds);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

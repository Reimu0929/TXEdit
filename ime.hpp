#pragma once

#include <SDL.h>
#include <gio/gio.h>
#include <functional>
#include <string>
#include <vector>

class Ime {
public:
    explicit Ime(std::function<void(const std::string&)> commit);
    ~Ime();
    Ime(const Ime&) = delete;
    bool key(const SDL_KeyboardEvent& event, const std::string& typed);
    void focus(bool active);
    std::string toggle();
    void reset();
    bool available() const;
    const char* input_indicator() const;
    std::string preedit;
    int preedit_cursor = -1;
    std::vector<std::string> candidates;
    int selected = -1;
    bool changed = false;

private:
    static void signal(GDBusProxy*, gchar*, gchar*, GVariant*, gpointer);
    void update_preedit(GVariant* value);
    void call(const char* method);
    GVariant* controller(const char* method, const GVariantType* type);
    void refresh_input_method();
    GDBusProxy* proxy_ = nullptr;
    std::string input_method_;
    bool key_error_reported_ = false;
    std::function<void(const std::string&)> commit_;
};

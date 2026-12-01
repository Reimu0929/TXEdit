#include "setup.hpp"

#include "fcitx.hpp"
#include "storage.hpp"

#include <glib.h>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <unistd.h>

fs::path config_path() {
    if (const auto* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg)
        return fs::path(xdg) / "txedit/config.ini";
    if (const auto* home = std::getenv("HOME"); home && *home)
        return fs::path(home) / ".config/txedit/config.ini";
    throw std::runtime_error("Set XDG_CONFIG_HOME or HOME");
}

namespace {
std::string ask(const std::string& label, const std::string& fallback = {}) {
    std::cout << label;
    if (!fallback.empty()) std::cout << " [" << fallback << ']';
    std::cout << " > " << std::flush;
    std::string input;
    if (!std::getline(std::cin, input)) throw std::runtime_error("設定を中断しました");
    return input.empty() ? fallback : input;
}

#ifdef TXEDIT_AI
void configure_ai() {
    const auto path = config_path();
    const auto version = file_version(path);
    std::unique_ptr<GKeyFile, decltype(&g_key_file_free)> keys(g_key_file_new(), g_key_file_free);
    if (version.exists && !g_key_file_load_from_file(keys.get(), path.c_str(),
            static_cast<GKeyFileFlags>(G_KEY_FILE_KEEP_COMMENTS | G_KEY_FILE_KEEP_TRANSLATIONS), nullptr))
        throw std::runtime_error("既存の config.ini を読み込めません");
    const bool enabled_by_default = !g_key_file_has_key(keys.get(), "ai", "enabled", nullptr) ||
        g_key_file_get_boolean(keys.get(), "ai", "enabled", nullptr);
    const auto enabled = ask("AIチャットを有効にする (y/n)", enabled_by_default ? "y" : "n");
    if (enabled != "y" && enabled != "n") throw std::runtime_error("y または n を指定してください");
    if (enabled == "y") {
        const auto previous = [&](const char* name, const char* fallback) {
            std::unique_ptr<gchar, decltype(&g_free)> value(
                g_key_file_get_string(keys.get(), "ai", name, nullptr), g_free);
            return std::string(value && *value ? value.get() : fallback);
        };
        const auto url = ask("APIのベースURL (例 https://example.com/v1)", previous("base_url", ""));
        const auto model = ask("モデル名", previous("model", ""));
        const auto key = ask("APIキーを入れる環境変数名", previous("api_key_env", "TXEDIT_API_KEY"));
        const auto valid_var = !key.empty() && !g_ascii_isdigit(key.front()) &&
            key.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_") == std::string::npos;
        GError* url_error = nullptr;
        std::unique_ptr<GUri, decltype(&g_uri_unref)> uri(g_uri_parse(url.c_str(), G_URI_FLAGS_NONE, &url_error), g_uri_unref);
        g_clear_error(&url_error);
        if (!uri || !g_uri_get_host(uri.get()) || !*g_uri_get_host(uri.get()) ||
            (url.rfind("https://", 0) != 0 && url.rfind("http://", 0) != 0) ||
            g_uri_get_userinfo(uri.get()) || g_uri_get_query(uri.get()) || g_uri_get_fragment(uri.get()) ||
            url.find_first_of(" \t\r\n") != std::string::npos || model.empty() || !valid_var)
            throw std::runtime_error("APIのベースURL、モデル名、環境変数名を確認してください");
        g_key_file_set_string(keys.get(), "ai", "base_url", url.c_str());
        g_key_file_set_string(keys.get(), "ai", "model", model.c_str());
        g_key_file_set_string(keys.get(), "ai", "api_key_env", key.c_str());
    }
    g_key_file_set_boolean(keys.get(), "ai", "enabled", enabled == "y");
    gsize size;
    std::unique_ptr<gchar, decltype(&g_free)> data(g_key_file_to_data(keys.get(), &size, nullptr), g_free);
    fs::create_directories(path.parent_path());
    save_document({path, std::string(data.get(), size), 0, 0, 0, 0, 0, version});
    std::cout << "AI設定を保存しました " << path << '\n';
}
#endif
}

int run_setup() {
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
        throw std::runtime_error("--setup requires an interactive terminal");
    std::cout << "\nTXEdit 初期設定\n";
#ifdef TXEDIT_AI
    std::cout << "  1  日本語入力とAIチャット\n"
                 "  2  日本語入力\n"
                 "  3  AIチャット\n";
    const auto choice = ask("番号を選んでください (0: 終了)", "1");
    if (choice != "0" && choice != "1" && choice != "2" && choice != "3")
        throw std::runtime_error("1、2、3、0 のいずれかを指定してください");
#else
    std::cout << "  2  日本語入力\n";
    const auto choice = ask("番号を選んでください (0: 終了)", "2");
    if (choice != "0" && choice != "2") throw std::runtime_error("2 または 0 を指定してください");
#endif
    if (choice == "0") return 0;
    bool failed = false;
    if (choice == "1" || choice == "2") {
        try {
            configure_mozc();
            std::cout << "Fcitx 5の入力グループでMozcを使えるようになりました。\n";
        } catch (const std::exception& error) {
            std::cerr << "日本語入力の設定: " << error.what() << '\n'
                      << "不足時: sudo apt-get install --no-install-recommends dbus fcitx5 fcitx5-mozc\n";
            failed = true;
        }
    }
#ifdef TXEDIT_AI
    if (choice == "1" || choice == "3") configure_ai();
#endif
    return failed ? 1 : 0;
}

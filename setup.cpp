#include "setup.hpp"

#include "fcitx.hpp"
#include "config.hpp"

#include <iostream>
#include <stdexcept>
#include <string>
#include <unistd.h>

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
    Config config;
    const bool enabled_by_default = config.get("ai", "enabled").value_or("true") == "true";
    const auto enabled = ask("AIチャットを有効にする (y/n)", enabled_by_default ? "y" : "n");
    if (enabled != "y" && enabled != "n") throw std::runtime_error("y または n を指定してください");
    if (enabled == "y") {
        const auto previous = [&](const char* name, const char* fallback) {
            auto value = config.get("ai", name);
            return value && !value->empty() ? *value : std::string(fallback);
        };
        const auto url = ask("APIのベースURL (例 https://example.com/v1)", previous("base_url", ""));
        const auto model = ask("モデル名", previous("model", ""));
        const auto key = ask("APIキーを入れる環境変数名", previous("api_key_env", "TXEDIT_API_KEY"));
        if (!valid_api_url(url) || model.find_first_not_of(" \t") == std::string::npos || !valid_env_name(key))
            throw std::runtime_error("APIのベースURL、モデル名、環境変数名を確認してください");
        config.set("ai", "base_url", url);
        config.set("ai", "model", model);
        config.set("ai", "api_key_env", key);
    }
    config.set("ai", "enabled", enabled == "y" ? "true" : "false");
    config.save();
    std::cout << "AI設定を保存しました " << config_path() << '\n';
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

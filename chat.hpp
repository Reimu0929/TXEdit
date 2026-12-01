#pragma once

#include <atomic>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct ChatMessage {
    std::string role;
    std::string text;
};

struct ChatSettings {
    std::string base_url;
    std::string model;
    std::string system;
    std::string key_env = "TXEDIT_API_KEY";
    long timeout = 120;
};

class Chat {
public:
    Chat(ChatSettings settings, std::filesystem::path history);
    ~Chat();
    Chat(const Chat&) = delete;
    void send(std::string user);
    void cancel();
    bool poll();
    void new_chat();
    void reopen();
    std::string answer() const;
    const std::vector<ChatMessage>& history() const { return messages_; }
    bool busy() const { return worker_.joinable(); }
    std::string status() const { return status_; }

private:
    void run(std::vector<ChatMessage> request);
    void persist();
    void load(const std::filesystem::path& path);
    ChatSettings settings_;
    std::filesystem::path history_;
    std::filesystem::path loaded_;
    std::vector<ChatMessage> messages_;
    mutable std::mutex mutex_;
    std::thread worker_;
    std::atomic<bool> cancelled_{false};
    std::atomic<bool> done_{false};
    std::atomic<bool> changed_{false};
    std::string answer_;
    std::string failure_;
    std::string status_;
    unsigned requests_ = 0;
};

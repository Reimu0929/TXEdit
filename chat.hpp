#pragma once

#include "storage.hpp"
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

struct ChatEntry {
    std::filesystem::path path;
    std::string name;
    std::string model;
};

std::vector<ChatEntry> list_chats(const std::filesystem::path& legacy_dir, const std::string& default_model);
std::filesystem::path new_chat_path();
void rename_chat(const std::filesystem::path& path, const std::string& name);

class Chat {
public:
    Chat(ChatSettings settings, std::filesystem::path history, const std::string& new_name = {});
    ~Chat();
    Chat(const Chat&) = delete;
    void send(std::string user);
    void cancel();
    bool poll();
    std::string answer() const;
    std::string transcript() const;
    const std::string& name() const { return name_; }
    const std::string& model() const { return settings_.model; }
    const std::filesystem::path& path() const { return history_; }
    void rename(const std::string& name);
    void flush();
    bool busy() const { return worker_.joinable(); }
    std::string status() const { return status_; }

private:
    void run(std::vector<ChatMessage> request);
    void persist();
    ChatSettings settings_;
    std::filesystem::path history_;
    FileVersion version_;
    std::string name_;
    std::vector<ChatMessage> messages_;
    mutable std::mutex mutex_;
    std::thread worker_;
    std::atomic<bool> cancelled_{false};
    std::atomic<bool> done_{false};
    std::atomic<bool> changed_{false};
    std::string answer_;
    std::string failure_;
    std::string status_;
    bool unsaved_ = false;
};

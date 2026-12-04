#include "chat.hpp"
#include "document.hpp"
#include "storage.hpp"

#include <curl/curl.h>
#include <json-c/json.h>
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <glib.h>
#include <cstdlib>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <sys/file.h>
#include <system_error>
#include <unistd.h>

namespace {
using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;
using Curl = std::unique_ptr<CURL, decltype(&curl_easy_cleanup)>;
using Headers = std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)>;
constexpr size_t response_limit = 1024 * 1024;
constexpr size_t history_limit = 4 * 1024 * 1024;

json_object* field(json_object* value, const char* name, json_type type) {
    json_object* child = nullptr;
    return value && json_object_object_get_ex(value, name, &child) &&
           json_object_is_type(child, type) ? child : nullptr;
}

std::string string_field(json_object* value, const char* name) {
    if (auto* part = field(value, name, json_type_string))
        return {json_object_get_string(part), static_cast<size_t>(json_object_get_string_len(part))};
    return {};
}

json_object* message(const ChatMessage& entry) {
    auto* item = json_object_new_object();
    json_object_object_add(item, "role", json_object_new_string(entry.role.c_str()));
    json_object_object_add(item, "content", json_object_new_string_len(entry.text.data(), entry.text.size()));
    return item;
}

struct Conversation {
    std::string name;
    std::string model;
    std::vector<ChatMessage> messages;
};

bool valid_label(std::string_view label) {
    return !label.empty() && valid_text(label) &&
           label.find_first_not_of(' ') != std::string_view::npos &&
           std::none_of(label.begin(), label.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

void check_name(const std::string& name) {
    if (name.size() > 256 || !valid_label(name))
        throw std::runtime_error("Enter a chat name (up to 256 UTF-8 bytes)");
}

fs::path chat_directory() {
    const auto* home = std::getenv("HOME");
    if (!home || !*home) throw std::runtime_error("Set HOME to use chat history");
    const auto directory = fs::path(home) / ".TXEdit";
    if (mkdir(directory.c_str(), 0700) < 0 && errno != EEXIST)
        throw std::system_error(errno, std::generic_category(), "Create .TXEdit");
    if (!fs::is_directory(fs::symlink_status(directory)))
        throw std::runtime_error("Expected .TXEdit to be a directory");
    return directory;
}

Json read_chat(const fs::path& path) {
    const auto bytes = read_text(path);
    Json root(json_tokener_parse(bytes.c_str()), json_object_put);
    if (!field(root.get(), "messages", json_type_array))
        throw std::runtime_error("Invalid chat history");
    return root;
}

Conversation read_conversation(json_object* root) {
    Conversation value{string_field(root, "name"), string_field(root, "model"), {}};
    auto* array = field(root, "messages", json_type_array);
    for (size_t i = 0; i < json_object_array_length(array); ++i) {
        auto* item = json_object_array_get_idx(array, i);
        auto role = string_field(item, "role");
        auto text = string_field(item, "content");
        if ((role != "user" && role != "assistant") || !valid_text(text))
            throw std::runtime_error("Invalid chat message");
        value.messages.push_back({std::move(role), std::move(text)});
    }
    return value;
}

FileVersion save_chat(const fs::path& path, const FileVersion& expected, const std::string& name,
                      const std::string& model, const std::vector<ChatMessage>& messages) {
    Json root(json_object_new_object(), json_object_put);
    json_object_object_add(root.get(), "name", json_object_new_string(name.c_str()));
    json_object_object_add(root.get(), "model", json_object_new_string(model.c_str()));
    auto* array = json_object_new_array();
    for (const auto& entry : messages) json_object_array_add(array, message(entry));
    json_object_object_add(root.get(), "messages", array);
    std::string data = json_object_to_json_string_ext(root.get(), JSON_C_TO_STRING_PLAIN);
    if (data.size() > document_limit) throw std::runtime_error("Chat history exceeds the file size limit");
    struct Lock {
        int fd;
        ~Lock() { if (fd >= 0) close(fd); }
    } lock{open((path.parent_path() / ".chat.lock").c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600)};
    if (lock.fd < 0 || flock(lock.fd, LOCK_EX) < 0)
        throw std::runtime_error("Cannot lock chat history");
    return save_document({path, std::move(data), 0, 0, 0, 0, 0, expected});
}

bool is_chat_file(const fs::directory_entry& entry) {
    return entry.path().filename().string().rfind("chat-", 0) == 0 &&
           entry.path().extension() == ".json" && fs::is_regular_file(entry.symlink_status());
}

void import_chats(const fs::path& source, const fs::path& directory, const std::string& default_model) {
    if (!fs::is_directory(source)) return;
    for (const auto& entry : fs::directory_iterator(source)) {
        if (!is_chat_file(entry) && !(entry.path().filename() == "chat.json" &&
                                      fs::is_regular_file(entry.symlink_status()))) continue;
        const auto path = fs::absolute(entry.path()).lexically_normal();
        const std::unique_ptr<gchar, decltype(&g_free)> id(
            g_compute_checksum_for_string(G_CHECKSUM_SHA256, path.c_str(), -1), g_free);
        const auto target = directory / ("chat-import-" + std::string(id.get()) + ".json");
        if (file_version(target).exists) continue;
        Conversation value;
        try {
            const auto root = read_chat(path);
            value = read_conversation(root.get());
        } catch (const std::exception& error) {
            g_warning("Cannot import %s: %s", path.c_str(), error.what());
            continue;
        }
        if (!valid_label(value.model)) value.model = default_model;
        if (!valid_label(value.name) || value.name.size() > 256)
            value.name = entry.path().filename() == "chat.json" ? "Imported chat" :
                "Imported " + entry.path().stem().string();
        try {
            save_chat(target, {}, value.name, value.model, value.messages);
        } catch (const std::exception&) {
            if (!file_version(target).exists) throw;
        }
    }
}

struct EventStream {
    std::string pending;
    std::string data;
    std::string error;
    bool finished = false;
    std::function<void(std::string)> append;

    void event() {
        if (data.empty()) return;
        if (data == "[DONE]") {
            finished = true;
        } else {
            Json value(json_tokener_parse(data.c_str()), json_object_put);
            if (!value) throw std::runtime_error("Invalid SSE JSON");
            if (field(value.get(), "error", json_type_object))
                throw std::runtime_error("API returned a stream error");
            auto* choices = field(value.get(), "choices", json_type_array);
            auto* choice = choices && json_object_array_length(choices)
                ? json_object_array_get_idx(choices, 0) : nullptr;
            auto text = string_field(field(choice, "delta", json_type_object), "content");
            if (!text.empty()) append(std::move(text));
        }
        data.clear();
    }

    void feed(std::string_view bytes) {
        if (pending.size() + bytes.size() > response_limit)
            throw std::runtime_error("SSE line too large");
        pending.append(bytes);
        size_t used = 0;
        for (auto newline = pending.find('\n'); newline != std::string::npos;
             newline = pending.find('\n', used)) {
            auto line = std::string_view(pending).substr(used, newline - used);
            used = newline + 1;
            if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
            if (line.empty()) {
                event();
            } else if (line.substr(0, 5) == "data:") {
                line.remove_prefix(5);
                if (!line.empty() && line.front() == ' ') line.remove_prefix(1);
                if (data.size() + line.size() + 1 > response_limit)
                    throw std::runtime_error("SSE event too large");
                if (!data.empty()) data += '\n';
                data.append(line);
            }
        }
        pending.erase(0, used);
    }
};
}

std::vector<ChatEntry> list_chats(const fs::path& legacy_dir, const std::string& default_model) {
    const auto directory = chat_directory();
    import_chats(legacy_dir, directory, default_model);
    std::vector<ChatEntry> list;
    for (const auto& entry : fs::directory_iterator(directory)) {
        if (!is_chat_file(entry)) continue;
        try {
            const auto root = read_chat(entry.path());
            ChatEntry item{entry.path(), string_field(root.get(), "name"), string_field(root.get(), "model")};
            check_name(item.name);
            if (!valid_label(item.model)) throw std::runtime_error("Invalid model");
            list.push_back(std::move(item));
        } catch (const std::exception& error) {
            g_warning("Cannot list %s: %s", entry.path().c_str(), error.what());
        }
    }
    std::sort(list.begin(), list.end(), [](const auto& a, const auto& b) {
        return a.name == b.name ? a.path < b.path : a.name < b.name;
    });
    return list;
}

fs::path new_chat_path() {
    const std::unique_ptr<gchar, decltype(&g_free)> id(g_uuid_string_random(), g_free);
    return chat_directory() / ("chat-" + std::string(id.get()) + ".json");
}

void rename_chat(const fs::path& path, const std::string& name) {
    check_name(name);
    const auto version = file_version(path);
    const auto root = read_chat(path);
    const auto value = read_conversation(root.get());
    save_chat(path, version, name, value.model, value.messages);
}

Chat::Chat(ChatSettings settings, fs::path history, const std::string& new_name)
    : settings_(std::move(settings)), history_(std::move(history)), version_(file_version(history_)) {
    static const struct CurlRuntime {
        CURLcode status = curl_global_init(CURL_GLOBAL_DEFAULT);
        ~CurlRuntime() { if (status == CURLE_OK) curl_global_cleanup(); }
    } runtime;
    if (runtime.status != CURLE_OK) throw std::runtime_error("Cannot initialize libcurl");
    while (!settings_.base_url.empty() && settings_.base_url.back() == '/') settings_.base_url.pop_back();
    if ((settings_.base_url.rfind("https://", 0) != 0 && settings_.base_url.rfind("http://", 0) != 0) ||
        settings_.base_url.find_first_of("\r\n?#") != std::string::npos)
        throw std::runtime_error("Set a valid chat base URL");
    if (!new_name.empty()) {
        if (version_.exists) throw std::runtime_error("Chat already exists");
        check_name(new_name);
        if (!valid_label(settings_.model)) throw std::runtime_error("Set a valid chat model");
        name_ = new_name;
        persist();
        status_ = "New chat";
    } else {
        const auto root = read_chat(history_);
        auto value = read_conversation(root.get());
        check_name(value.name);
        if (!valid_label(value.model)) throw std::runtime_error("Invalid chat model");
        name_ = std::move(value.name);
        settings_.model = std::move(value.model);
        messages_ = std::move(value.messages);
        if (!messages_.empty() && messages_.back().role == "assistant") answer_ = messages_.back().text;
        status_ = "Resumed";
    }
}

Chat::~Chat() {
    cancel();
    if (worker_.joinable()) worker_.join();
}

void Chat::send(std::string user) {
    if (busy() || user.empty()) return;
    flush();
    std::vector<ChatMessage> request = messages_;
    request.push_back({"user", std::move(user)});
    size_t bytes = 0;
    for (const auto& entry : request) bytes += entry.text.size();
    if (bytes > history_limit) throw std::runtime_error("Start a new chat to continue");
    const auto preceding = messages_.size();
    messages_ = request;
    try {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            answer_.clear();
            failure_.clear();
        }
        cancelled_ = done_ = changed_ = false;
        worker_ = std::thread([this, request = std::move(request)]() mutable {
            try {
                run(std::move(request));
            } catch (const std::exception& error) {
                std::lock_guard<std::mutex> lock(mutex_);
                failure_ = error.what();
            }
            done_ = true;
        });
    } catch (...) {
        messages_.resize(preceding);
        throw;
    }
    status_ = "Generating...  Esc cancels";
}

void Chat::cancel() { cancelled_ = true; }

std::string Chat::answer() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return answer_;
}

bool Chat::poll() {
    if (!done_ || !worker_.joinable()) return changed_.exchange(false);
    worker_.join();
    if (cancelled_ || !failure_.empty()) {
        messages_.pop_back();
        status_ = cancelled_ ? "Cancelled" : failure_;
    } else {
        messages_.push_back({"assistant", answer_});
        unsaved_ = true;
        status_ = "Received";
    }
    try {
        flush();
    } catch (const std::exception& error) {
        status_ += std::string(" / history: ") + error.what();
    }
    return true;
}

std::string Chat::transcript() const {
    std::string text;
    for (const auto& message : messages_) {
        if (!text.empty()) text += "\n\n";
        text += message.role == "user" ? "You:\n" : "AI:\n";
        text += message.text;
    }
    if (busy()) {
        auto pending = answer();
        if (!pending.empty()) text += "\n\nAI:\n" + pending;
    }
    return text;
}

void Chat::rename(const std::string& name) {
    if (busy()) throw std::runtime_error("Wait for the chat to finish");
    check_name(name);
    version_ = save_chat(history_, version_, name, settings_.model, messages_);
    name_ = name;
    unsaved_ = false;
}

void Chat::flush() {
    if (unsaved_ && !busy()) persist();
}

void Chat::persist() {
    version_ = save_chat(history_, version_, name_, settings_.model, messages_);
    unsaved_ = false;
}

void Chat::run(std::vector<ChatMessage> request) {
    Json body(json_object_new_object(), json_object_put);
    auto* messages = json_object_new_array();
    if (!settings_.system.empty()) json_object_array_add(messages, message({"system", settings_.system}));
    for (const auto& entry : request) json_object_array_add(messages, message(entry));
    json_object_object_add(body.get(), "messages", messages);
    json_object_object_add(body.get(), "model", json_object_new_string(settings_.model.c_str()));
    json_object_object_add(body.get(), "stream", json_object_new_boolean(true));
    Curl curl(curl_easy_init(), curl_easy_cleanup);
    if (!curl) throw std::runtime_error("Cannot allocate libcurl request");
    Headers headers(curl_slist_append(nullptr, "Content-Type: application/json"), curl_slist_free_all);
    if (!headers) throw std::bad_alloc();
    if (const auto* key = std::getenv(settings_.key_env.c_str()); key && *key) {
        if (settings_.base_url.rfind("https://", 0) != 0)
            throw std::runtime_error("Use HTTPS for API authentication");
        const std::string auth = std::string("Authorization: Bearer ") + key;
        if (auth.find_first_of("\r\n") != std::string::npos)
            throw std::runtime_error("Invalid API credential");
        if (!curl_slist_append(headers.get(), auth.c_str())) throw std::bad_alloc();
    }
    EventStream stream;
    stream.append = [this](std::string text) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (answer_.size() + text.size() > response_limit || !valid_text(text))
            throw std::runtime_error("Invalid or oversized response");
        answer_ += text;
        changed_ = true;
    };
    const auto url = settings_.base_url + "/chat/completions";
    curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
    curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS, json_object_to_json_string_ext(body.get(), JSON_C_TO_STRING_PLAIN));
    curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl.get(), CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, std::min(settings_.timeout, 15L));
    curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, settings_.timeout);
    curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &cancelled_);
    curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION,
        +[](void* value, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int {
            return static_cast<std::atomic<bool>*>(value)->load() ? 1 : 0;
        });
    curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &stream);
    curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION,
        +[](char* data, size_t size, size_t count, void* context) -> size_t {
            auto& events = *static_cast<EventStream*>(context);
            try {
                events.feed({data, size * count});
                return size * count;
            } catch (const std::exception& error) {
                events.error = error.what();
                return 0;
            }
        });
    const auto result = curl_easy_perform(curl.get());
    if (cancelled_) return;
    long code = 0;
    curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &code);
    if (code && (code < 200 || code >= 300))
        throw std::runtime_error("HTTP " + std::to_string(code));
    if (!stream.error.empty()) throw std::runtime_error(stream.error);
    if (result != CURLE_OK) throw std::runtime_error(curl_easy_strerror(result));
    if (!stream.finished) throw std::runtime_error("Stream ended before [DONE]");
}

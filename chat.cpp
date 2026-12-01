#include "chat.hpp"
#include "document.hpp"
#include "storage.hpp"

#include <curl/curl.h>
#include <json-c/json.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string_view>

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

Chat::Chat(ChatSettings settings, std::filesystem::path history)
    : settings_(std::move(settings)), history_(std::move(history)) {
    static const struct CurlRuntime {
        CURLcode status = curl_global_init(CURL_GLOBAL_DEFAULT);
        ~CurlRuntime() { if (status == CURLE_OK) curl_global_cleanup(); }
    } runtime;
    if (runtime.status != CURLE_OK) throw std::runtime_error("Cannot initialize libcurl");
    while (!settings_.base_url.empty() && settings_.base_url.back() == '/') settings_.base_url.pop_back();
    if ((settings_.base_url.rfind("https://", 0) != 0 &&
         settings_.base_url.rfind("http://", 0) != 0) ||
        settings_.base_url.find_first_of("\r\n?#") != std::string::npos ||
        settings_.model.empty())
        throw std::runtime_error("Set a valid chat base URL and model");
    if (file_version(history_).exists) load(history_);
}

Chat::~Chat() {
    cancel();
    if (worker_.joinable()) worker_.join();
}

void Chat::send(std::string user) {
    if (busy() || user.empty()) return;
    if (!loaded_.empty() && loaded_ != history_ && file_version(history_).exists) {
        const auto archive = history_.parent_path() / ("chat-" + std::to_string(
            std::chrono::system_clock::now().time_since_epoch().count()) + ".json");
        save_document({archive, read_text(history_), 0, 0, 0, 0, 0, {}});
    }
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
    ++requests_;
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
        status_ = "Received";
    }
    try {
        persist();
    } catch (const std::exception& error) {
        status_ += std::string(" / history: ") + error.what();
    }
    return true;
}

void Chat::new_chat() {
    if (busy()) return;
    if (file_version(history_).exists) {
        const auto ticks = std::chrono::system_clock::now().time_since_epoch().count();
        const auto archive = history_.parent_path() / ("chat-" + std::to_string(ticks) + ".json");
        auto text = read_text(history_);
        save_document({archive, std::move(text), 0, 0, 0, 0, 0, {}});
        std::filesystem::remove(history_);
    }
    messages_.clear();
    loaded_.clear();
    answer_.clear();
    status_ = "New chat";
}

void Chat::reopen() {
    if (busy()) return;
    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(history_.parent_path())) {
        const auto name = entry.path().filename().string();
        if (name.rfind("chat-", 0) == 0 && entry.path().extension() == ".json" &&
            std::filesystem::is_regular_file(entry.symlink_status()))
            files.push_back(entry.path());
    }
    std::sort(files.rbegin(), files.rend());
    if (file_version(history_).exists) files.insert(files.begin(), history_);
    if (files.empty()) {
        status_ = "No saved chats";
        return;
    }
    const auto current = std::find(files.begin(), files.end(), loaded_);
    const auto next = current == files.end() || std::next(current) == files.end()
        ? files.begin() : std::next(current);
    load(*next);
    status_ = "Saved chat " + std::to_string(next - files.begin() + 1) +
              "/" + std::to_string(files.size());
}

void Chat::load(const std::filesystem::path& path) {
    auto bytes = read_text(path);
    Json root(json_tokener_parse(bytes.c_str()), json_object_put);
    auto* array = field(root.get(), "messages", json_type_array);
    if (!array) throw std::runtime_error("Invalid chat history");
    if (auto* count = field(root.get(), "requests", json_type_int))
        requests_ = std::max(requests_, static_cast<unsigned>(json_object_get_int(count)));
    std::vector<ChatMessage> loaded;
    for (size_t i = 0; i < json_object_array_length(array); ++i) {
        auto* item = json_object_array_get_idx(array, i);
        auto role = string_field(item, "role");
        auto text = string_field(item, "content");
        if ((role != "user" && role != "assistant") || !valid_text(text))
            throw std::runtime_error("Invalid chat message");
        loaded.push_back({std::move(role), std::move(text)});
    }
    loaded_ = path;
    messages_ = std::move(loaded);
    answer_ = !messages_.empty() && messages_.back().role == "assistant" ? messages_.back().text : "";
}

void Chat::persist() {
    Json root(json_object_new_object(), json_object_put);
    auto* array = json_object_new_array();
    for (const auto& entry : messages_) json_object_array_add(array, message(entry));
    json_object_object_add(root.get(), "messages", array);
    json_object_object_add(root.get(), "requests", json_object_new_int64(requests_));
    save_document({history_, json_object_to_json_string_ext(root.get(), JSON_C_TO_STRING_PLAIN),
                   0, 0, 0, 0, 0, file_version(history_)});
    loaded_ = history_;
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

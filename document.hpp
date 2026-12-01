#pragma once

#include <cstddef>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

bool valid_text(std::string_view text);
std::vector<size_t> graphemes(std::string_view text);

class Document {
public:
    explicit Document(std::string_view initial = {});
    size_t size() const;
    std::string text() const;
    std::string slice(size_t start, size_t count) const;
    size_t cursor = 0;
    size_t anchor = 0;
    bool dirty() const { return state_ != saved_; }
    unsigned long long generation() const { return generation_; }
    void mark_saved(unsigned long long generation);
    void replace(size_t start, size_t end, std::string_view inserted);
    void insert(std::string_view inserted);
    void undo();
    void redo();
    const std::vector<size_t>& lines() const { return lines_; }

private:
    struct Change {
        size_t start;
        std::string removed;
        std::string inserted;
        unsigned long long before;
        unsigned long long after;
    };
    void apply(size_t start, size_t count, std::string_view inserted);
    void move_gap(size_t position);
    std::vector<char> buffer_;
    size_t left_ = 0;
    size_t right_ = 0;
    std::vector<size_t> lines_{0};
    std::deque<Change> history_;
    size_t applied_ = 0;
    size_t history_bytes_ = 0;
    unsigned long long generation_ = 0;
    unsigned long long state_ = 0;
    std::optional<unsigned long long> saved_ = 0;
};

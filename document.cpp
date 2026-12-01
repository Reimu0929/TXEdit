#include "document.hpp"

#include <glib.h>
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>
#include <algorithm>
#include <cstring>
#include <memory>
#include <stdexcept>

bool valid_text(std::string_view text) {
    return text.empty() || g_utf8_validate(text.data(), text.size(), nullptr);
}

std::vector<size_t> graphemes(std::string_view text) {
    std::vector<size_t> positions{0};
    if (text.empty()) return positions;
    if (!valid_text(text)) throw std::invalid_argument("Invalid UTF-8 text");

    using Pattern = std::unique_ptr<pcre2_code, decltype(&pcre2_code_free)>;
    const auto compile = [](const char* expression) {
        int error;
        PCRE2_SIZE offset;
        Pattern value(pcre2_compile(reinterpret_cast<PCRE2_SPTR>(expression),
                      PCRE2_ZERO_TERMINATED, PCRE2_UTF, &error, &offset, nullptr), pcre2_code_free);
        if (!value) throw std::runtime_error("Cannot compile the grapheme pattern");
        return value;
    };
    static const auto pattern = compile(R"(\X)");
    static const auto pictograph = compile(R"(\p{Extended_Pictographic})");

    std::unique_ptr<pcre2_match_data, decltype(&pcre2_match_data_free)>
        match(pcre2_match_data_create_from_pattern(pattern.get(), nullptr), pcre2_match_data_free);
    if (!match) throw std::bad_alloc();
    const auto bytes = reinterpret_cast<PCRE2_SPTR>(text.data());
    while (positions.back() < text.size()) {
        const auto start = positions.back();
        const auto result = pcre2_match(pattern.get(), bytes, text.size(), start,
            PCRE2_ANCHORED | PCRE2_NO_UTF_CHECK, match.get(), nullptr);
        if (result < 0) throw std::runtime_error("Cannot find a grapheme boundary");
        const auto end = pcre2_get_ovector_pointer(match.get())[1];
        // PCRE2 10.42 can join adjacent pictographs even without a ZWJ.
        if (end - start >= 4) {
            bool seen_pictograph = false;
            for (auto next = start; next < end;) {
                const auto found = pcre2_match(pictograph.get(), bytes, end, next,
                    PCRE2_NO_UTF_CHECK, match.get(), nullptr);
                if (found == PCRE2_ERROR_NOMATCH) break;
                if (found < 0) throw std::runtime_error("Cannot find a pictograph boundary");
                const auto* bounds = pcre2_get_ovector_pointer(match.get());
                const auto point = bounds[0];
                if (seen_pictograph) {
                    const auto* previous = g_utf8_find_prev_char(text.data(), text.data() + point);
                    if (previous && g_utf8_get_char(previous) != 0x200d) positions.push_back(point);
                }
                seen_pictograph = true;
                next = bounds[1];
            }
        }
        positions.push_back(end);
    }
    return positions;
}

Document::Document(std::string_view initial) : buffer_(256), right_(256) {
    if (!valid_text(initial)) throw std::invalid_argument("Invalid UTF-8 text");
    apply(0, 0, initial);
    cursor = anchor = 0;
}

size_t Document::size() const {
    return buffer_.size() - (right_ - left_);
}

std::string Document::text() const { return slice(0, size()); }

std::string Document::slice(size_t start, size_t count) const {
    if (start > size()) throw std::out_of_range("Invalid document offset");
    count = std::min(count, size() - start);
    const auto before_gap = start < left_ ? std::min(count, left_ - start) : 0;
    std::string value;
    if (before_gap) value.append(buffer_.data() + start, before_gap);
    if (count > before_gap)
        value.append(buffer_.data() + start + before_gap + right_ - left_, count - before_gap);
    return value;
}

void Document::move_gap(size_t position) {
    if (position < left_) {
        const auto count = left_ - position;
        std::memmove(buffer_.data() + right_ - count, buffer_.data() + position, count);
        right_ -= count;
    } else if (position > left_) {
        const auto count = position - left_;
        std::memmove(buffer_.data() + left_, buffer_.data() + right_, count);
        right_ += count;
    }
    left_ = position;
}

void Document::apply(size_t start, size_t count, std::string_view inserted) {
    const size_t available = right_ - left_ + count;
    if (available < inserted.size()) {
        const auto old_size = buffer_.size();
        const auto extra = std::max(old_size / 2, inserted.size() - available);
        buffer_.resize(old_size + extra);
        std::memmove(buffer_.data() + right_ + extra, buffer_.data() + right_, old_size - right_);
        right_ += extra;
    }

    const auto first = std::upper_bound(lines_.begin(), lines_.end(), start);
    const auto last = std::upper_bound(first, lines_.end(), start + count);
    std::vector<size_t> new_lines;
    for (size_t i = 0; i < inserted.size(); ++i)
        if (inserted[i] == '\n') new_lines.push_back(start + i + 1);
    const auto index = static_cast<size_t>(first - lines_.begin());
    const auto end_index = static_cast<size_t>(last - lines_.begin());
    lines_.reserve(lines_.size() + new_lines.size());
    const auto kept = lines_.erase(lines_.begin() + index, lines_.begin() + end_index);
    for (auto it = kept; it != lines_.end(); ++it) *it = *it - count + inserted.size();
    lines_.insert(kept, new_lines.begin(), new_lines.end());

    move_gap(start);
    right_ += count;
    if (!inserted.empty()) std::memcpy(buffer_.data() + left_, inserted.data(), inserted.size());
    left_ += inserted.size();
    cursor = anchor = left_;
}

void Document::replace(size_t start, size_t end, std::string_view inserted) {
    if (start > end || end > size() || !valid_text(inserted))
        throw std::invalid_argument("Invalid edit range or UTF-8");
    const auto byte = [this](size_t i) {
        return static_cast<unsigned char>(buffer_[i < left_ ? i : i + right_ - left_]);
    };
    if ((start < size() && (byte(start) & 0xc0) == 0x80) ||
        (end < size() && (byte(end) & 0xc0) == 0x80))
        throw std::invalid_argument("Edit splits a UTF-8 code point");
    auto removed = slice(start, end - start);
    if (removed == inserted) {
        cursor = anchor = end;
        return;
    }

    Change change{start, std::move(removed), std::string(inserted), state_, generation_ + 1};
    apply(start, end - start, inserted);
    while (history_.size() > applied_) {
        history_bytes_ -= history_.back().inserted.size() + history_.back().removed.size();
        history_.pop_back();
    }
    state_ = ++generation_;
    history_bytes_ += change.inserted.size() + change.removed.size();
    history_.push_back(std::move(change));
    while (history_bytes_ > 4 * 1024 * 1024 || history_.size() > 2048) {
        history_bytes_ -= history_.front().inserted.size() + history_.front().removed.size();
        history_.pop_front();
    }
    applied_ = history_.size();
}

void Document::insert(std::string_view inserted) {
    replace(std::min(cursor, anchor), std::max(cursor, anchor), inserted);
}

void Document::undo() {
    if (applied_ == 0) return;
    const auto& change = history_[applied_ - 1];
    apply(change.start, change.inserted.size(), change.removed);
    --applied_;
    state_ = change.before;
    ++generation_;
}

void Document::redo() {
    if (applied_ == history_.size()) return;
    const auto& change = history_[applied_];
    apply(change.start, change.removed.size(), change.inserted);
    ++applied_;
    state_ = change.after;
    ++generation_;
}

void Document::mark_saved(unsigned long long generation) {
    if (generation == generation_) saved_ = state_;
    else saved_.reset();
}

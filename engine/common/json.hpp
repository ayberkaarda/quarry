#pragma once

#include "engine/common/text.hpp"

#include <chrono>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace quarry {

/// Writes JSON from left to right and puts the commas.
class JsonWriter {
  public:
    void open(char bracket) {
        separate();
        text_ += bracket;
        first_ = true;
    }
    void close(char bracket) {
        text_ += bracket;
        first_ = false;
    }
    JsonWriter& key(std::string_view name) {
        separate();
        text_ += json_text(name) + ":";
        first_ = true; // no comma before the value
        return *this;
    }
    void value(std::string_view text) { raw(json_text(text)); }
    void value(const std::string& text) { value(std::string_view(text)); }
    void value(const char* text) { value(std::string_view(text)); }
    void value(bool truth) { raw(truth ? "true" : "false"); }
    void value(std::uint64_t number) { raw(std::format("{}", number)); }
    void null() { raw("null"); }
    /// Numbers of rows are whole, and more digits than these would say nothing.
    void rows(double number) {
        raw(number < 1e15 ? std::format("{:.0f}", number) : std::format("{:.6e}", number));
    }
    void number(double number) { raw(std::format("{:.6g}", number)); }
    void milliseconds(double nanoseconds) { number(nanoseconds / 1e6); }
    void milliseconds(std::chrono::nanoseconds time) { milliseconds(static_cast<double>(time.count())); }

    template <class List, class Each>
    void list(std::string_view name, const List& items, Each each) {
        key(name).open('[');
        for (const auto& item : items)
            each(item);
        close(']');
    }
    /// JSON that is finished already.
    void raw(std::string_view text) {
        separate();
        text_ += text;
    }
    [[nodiscard]] std::string take() { return std::move(text_); }

  private:
    void separate() {
        if (!first_)
            text_ += ',';
        first_ = false;
    }

    std::string text_;
    bool first_ = true;
};

} // namespace quarry

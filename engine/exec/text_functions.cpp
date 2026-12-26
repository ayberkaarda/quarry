#include "engine/exec/text_functions.hpp"

#include "engine/common/utf8.hpp"

#include <algorithm>

namespace quarry::exec {

bool like(std::string_view text, std::string_view pattern) {
    std::size_t at = 0;
    std::size_t wanted = 0;
    // After a % that was met: where the pattern goes on, and where to try next.
    std::size_t resume_pattern = std::string_view::npos;
    std::size_t resume_text = 0;
    while (at < text.size()) {
        if (wanted < pattern.size() && pattern[wanted] == '%') {
            resume_pattern = ++wanted;
            resume_text = at;
        } else if (wanted < pattern.size() && pattern[wanted] == '_') {
            ++wanted;
            at = utf8::next(text, at);
        } else if (wanted < pattern.size() && pattern[wanted] == text[at]) {
            ++wanted;
            ++at;
        } else if (resume_pattern != std::string_view::npos) {
            wanted = resume_pattern;
            resume_text = utf8::next(text, resume_text);
            at = resume_text;
        } else {
            return false;
        }
    }
    while (wanted < pattern.size() && pattern[wanted] == '%')
        ++wanted;
    return wanted == pattern.size();
}

std::string_view substring(std::string_view text, std::int64_t begin, std::int64_t length) {
    static constexpr std::int64_t far = 1'000'000'000'000;
    const auto size = static_cast<std::int64_t>(utf8::length(text));
    std::int64_t from = std::clamp(begin, -far, far);
    from = from < 0 ? size + from : from - 1;
    std::int64_t to = from + std::clamp(length, -far, far);
    if (to < from)
        std::swap(from, to);
    from = std::clamp<std::int64_t>(from, 0, size);
    to = std::clamp<std::int64_t>(to, 0, size);
    std::size_t first = 0;
    std::int64_t character = 0;
    for (; character < from; ++character)
        first = utf8::next(text, first);
    std::size_t last = first;
    for (; character < to; ++character)
        last = utf8::next(text, last);
    return text.substr(first, last - first);
}

std::string_view trim_spaces(std::string_view text) {
    const std::size_t begin = text.find_first_not_of(' ');
    if (begin == std::string_view::npos)
        return {};
    return text.substr(begin, text.find_last_not_of(' ') - begin + 1);
}

std::string_view change_case(std::string_view text, bool upper, TextArena& arena) {
    if (text.empty())
        return {};
    char* const place = arena.allocate(text.size());
    const char first = upper ? 'a' : 'A';
    const char last = upper ? 'z' : 'Z';
    std::ranges::transform(text, place, [&](char character) {
        const bool change = character >= first && character <= last;
        return change ? static_cast<char>(character + (upper ? 'A' - 'a' : 'a' - 'A')) : character;
    });
    return {place, text.size()};
}

} // namespace quarry::exec

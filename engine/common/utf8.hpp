#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace quarry::utf8 {

[[nodiscard]] constexpr bool continues(char byte) {
    return (static_cast<unsigned char>(byte) & 0xc0U) == 0x80U;
}

/// The number of characters. The text has to be valid.
[[nodiscard]] constexpr std::size_t length(std::string_view text) {
    std::size_t count = 0;
    for (const char byte : text)
        count += continues(byte) ? 0 : 1;
    return count;
}

/// The byte where the character after the one at `at` begins.
[[nodiscard]] constexpr std::size_t next(std::string_view text, std::size_t at) {
    ++at;
    while (at < text.size() && continues(text[at]))
        ++at;
    return at;
}

/// The first byte that is wrong, or the size of the text.
[[nodiscard]] constexpr std::size_t find_invalid(std::string_view text) {
    std::size_t at = 0;
    while (at < text.size()) {
        const auto lead = static_cast<unsigned char>(text[at]);
        if (lead < 0x80) {
            ++at;
            continue;
        }
        const std::size_t size = lead >= 0xf0 ? 4 : lead >= 0xe0 ? 3 : 2;
        if (lead < 0xc2 || lead > 0xf4 || at + size > text.size())
            return at;
        std::uint32_t code = lead & (0x7fU >> size);
        for (std::size_t index = 1; index < size; ++index) {
            if (!continues(text[at + index]))
                return at;
            code = (code << 6U) | (static_cast<unsigned char>(text[at + index]) & 0x3fU);
        }
        // Too long forms, halves of pairs, and numbers above the last character.
        if ((size == 3 && code < 0x800) || (size == 4 && code < 0x10000) || code > 0x10ffff ||
            (code >= 0xd800 && code <= 0xdfff)) {
            return at;
        }
        at += size;
    }
    return at;
}

} // namespace quarry::utf8

#pragma once

#include "engine/common/error.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace quarry::sql {

enum class TokenKind : std::uint8_t {
    word,        // a keyword or a name; `text` is in lower case
    quoted_name, // "Name"; `text` is the name as written
    integer,
    decimal, // digits with a point
    real,    // digits with an exponent
    string,  // 'text'; `text` has the quotes removed
    symbol,
    end,
};

struct Token {
    TokenKind kind = TokenKind::end;
    std::string text;
    SourceRange where;

    [[nodiscard]] bool is_word(std::string_view word) const {
        return kind == TokenKind::word && text == word;
    }
    [[nodiscard]] bool is_symbol(std::string_view symbol) const {
        return kind == TokenKind::symbol && text == symbol;
    }
};

/// The longest query that is read.
inline constexpr std::size_t max_query_bytes = std::size_t{1} << 20U;

/// Splits a query into tokens. The last one always is of the kind `end`.
[[nodiscard]] Result<std::vector<Token>> tokenize(std::string_view query);

} // namespace quarry::sql

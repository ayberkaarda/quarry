#include "engine/sql/token.hpp"

#include "engine/common/utf8.hpp"

#include <array>
#include <format>
#include <optional>
#include <utility>

namespace quarry::sql {

namespace {

// The functions of <cctype> depend on the locale and are undefined for bytes above 127.
constexpr bool is_digit(char c) { return c >= '0' && c <= '9'; }
constexpr bool is_space(char c) { return c == ' ' || (c >= '\t' && c <= '\r'); }
constexpr bool begins_word(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
           static_cast<unsigned char>(c) >= 0x80;
}
constexpr bool continues_word(char c) { return begins_word(c) || is_digit(c) || c == '$'; }
constexpr char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

class Lexer {
  public:
    explicit Lexer(std::string_view query) : query_(query) {}

    Result<std::vector<Token>> run() {
        std::vector<Token> tokens;
        while (true) {
            if (auto skipped = skip_blanks(); !skipped)
                return std::unexpected(std::move(skipped.error()));
            begin_ = at_;
            if (at_ == query_.size()) {
                tokens.push_back(token(TokenKind::end, {}));
                return tokens;
            }
            auto next = read();
            if (!next)
                return std::unexpected(std::move(next.error()));
            tokens.push_back(std::move(*next));
        }
    }

  private:
    [[nodiscard]] char peek(std::size_t ahead = 0) const {
        return at_ + ahead < query_.size() ? query_[at_ + ahead] : '\0';
    }
    [[nodiscard]] SourceRange range() const {
        return {static_cast<std::uint32_t>(begin_), static_cast<std::uint32_t>(at_)};
    }
    [[nodiscard]] Token token(TokenKind kind, std::string text) const {
        return {kind, std::move(text), range()};
    }

    Result<void> skip_blanks() {
        while (at_ < query_.size()) {
            if (is_space(peek())) {
                ++at_;
            } else if (peek() == '-' && peek(1) == '-') {
                while (at_ < query_.size() && peek() != '\n')
                    ++at_;
            } else if (peek() == '/' && peek(1) == '*') {
                begin_ = at_;
                const std::size_t end = query_.find("*/", at_ + 2);
                if (end == std::string_view::npos) {
                    at_ += 2;
                    return fail(ErrorCode::syntax, "this comment has no end", "close it with */", range());
                }
                at_ = end + 2;
            } else {
                break;
            }
        }
        return {};
    }

    Result<Token> read() {
        const char c = peek();
        if (begins_word(c))
            return read_word();
        if (is_digit(c) || (c == '.' && is_digit(peek(1))))
            return read_number();
        if (c == '\'')
            return read_quoted('\'', TokenKind::string, "this text has no closing quote");
        if (c == '"')
            return read_quoted('"', TokenKind::quoted_name, "this name has no closing quote");
        return read_symbol();
    }

    Token read_word() {
        std::string text;
        while (at_ < query_.size() && continues_word(peek()))
            text.push_back(lower(query_[at_++]));
        return token(TokenKind::word, std::move(text));
    }

    Result<Token> read_number() {
        TokenKind kind = TokenKind::integer;
        while (is_digit(peek()))
            ++at_;
        if (peek() == '.') {
            kind = TokenKind::decimal;
            ++at_;
            while (is_digit(peek()))
                ++at_;
        }
        if (lower(peek()) == 'e') {
            const std::size_t digits = peek(1) == '+' || peek(1) == '-' ? 2 : 1;
            if (is_digit(peek(digits))) {
                kind = TokenKind::real;
                at_ += digits;
                while (is_digit(peek()))
                    ++at_;
            }
        }
        if (at_ < query_.size() && continues_word(peek())) {
            while (at_ < query_.size() && continues_word(peek()))
                ++at_;
            return fail(ErrorCode::syntax,
                        std::format("{} is no number", query_.substr(begin_, at_ - begin_)),
                        "a name that begins with a digit needs double quotes", range());
        }
        return token(kind, std::string(query_.substr(begin_, at_ - begin_)));
    }

    /// Two quotes in a row stand for one.
    Result<Token> read_quoted(char quote, TokenKind kind, const char* problem) {
        std::string text;
        ++at_;
        while (at_ < query_.size()) {
            const char c = query_[at_++];
            if (c != quote) {
                text.push_back(c);
            } else if (peek() == quote) {
                text.push_back(quote);
                ++at_;
            } else {
                if (kind == TokenKind::quoted_name && text.empty()) {
                    return fail(ErrorCode::syntax, "a name cannot be empty", {}, range());
                }
                return token(kind, std::move(text));
            }
        }
        at_ = begin_ + 1;
        return fail(ErrorCode::syntax, problem, {}, range());
    }

    Result<Token> read_symbol() {
        static constexpr std::array<std::string_view, 6> pairs{"<>", "!=", "<=", ">=", "||", "::"};
        for (const std::string_view pair : pairs) {
            if (query_.substr(at_).starts_with(pair)) {
                at_ += 2;
                return token(TokenKind::symbol, std::string(pair == "!=" ? "<>" : pair));
            }
        }
        const char c = query_[at_++];
        if (std::string_view("+-*/%(),.;=<>").contains(c))
            return token(TokenKind::symbol, std::string(1, c));
        const auto byte = static_cast<unsigned>(static_cast<unsigned char>(c));
        return fail(ErrorCode::syntax,
                    byte < 0x20 || byte == 0x7f ? std::format("unexpected control character {:#04x}", byte)
                                                : std::format("unexpected character {}", c),
                    {}, range());
    }

    std::string_view query_;
    std::size_t at_ = 0;
    std::size_t begin_ = 0;
};

} // namespace

Result<std::vector<Token>> tokenize(std::string_view query) {
    if (query.size() > max_query_bytes) {
        return fail(ErrorCode::limit,
                    std::format("the query has {} bytes, the limit is {}", query.size(), max_query_bytes));
    }
    // Texts and names of the query become values, and those are always UTF-8.
    if (const std::size_t wrong = utf8::find_invalid(query); wrong < query.size()) {
        const auto at = static_cast<std::uint32_t>(wrong);
        return fail(ErrorCode::syntax, "the query is not UTF-8 here", "save the file as UTF-8",
                    SourceRange{at, at + 1});
    }
    return Lexer(query).run();
}

} // namespace quarry::sql

#pragma once

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <utility>

namespace quarry {

enum class ErrorCode : std::uint8_t {
    syntax,      // the text is no SQL
    unsupported, // SQL that this engine does not run
    binding,     // unknown or ambiguous names, wrong types
    overflow,    // a number does not fit its type
    conversion,  // a text is no number, date or boolean
    division,    // division by zero
    limit,       // a fixed limit of the engine was reached
    memory,      // the memory budget is used up and spilling cannot help
    cancelled,
    file,    // a file cannot be read or written
    damaged, // a file was read but its content is wrong
};

/// Bytes [begin, end) of the text of the query.
struct SourceRange {
    std::uint32_t begin = 0;
    std::uint32_t end = 0;

    friend bool operator==(const SourceRange&, const SourceRange&) = default;
};

struct Error {
    ErrorCode code;
    std::string message;
    std::string hint{};
    std::optional<SourceRange> where{};
};

template <class T>
using Result = std::expected<T, Error>;

[[nodiscard]] inline std::unexpected<Error> fail(ErrorCode code, std::string message, std::string hint = {},
                                                 std::optional<SourceRange> where = {}) {
    return std::unexpected(Error{code, std::move(message), std::move(hint), where});
}

} // namespace quarry

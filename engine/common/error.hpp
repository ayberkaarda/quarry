#pragma once

#include <cstdint>
#include <expected>
#include <memory>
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
    cardinality, // a subquery that is used as a value gave more than one row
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

/// Why the memory limit of a query was too small.
struct MemoryNeed {
    std::string step;            // as in "GROUP BY"
    std::uint64_t needed = 0;    // at once
    std::uint64_t available = 0; // what was left for the step
    std::uint64_t limit = 0;

    friend bool operator==(const MemoryNeed&, const MemoryNeed&) = default;
};

/// What only few errors have.
struct ErrorDetails {
    std::string replacement{}; // SQL that can take the place of `where`, or empty
    std::optional<MemoryNeed> memory{};

    friend bool operator==(const ErrorDetails&, const ErrorDetails&) = default;
};

/// Each level of a recursion keeps some of these on the stack, so what is rare is behind a pointer.
struct Error {
    ErrorCode code;
    std::string message;
    std::string hint{};
    std::optional<SourceRange> where{};
    std::shared_ptr<const ErrorDetails> details{}; // or null

    friend bool operator==(const Error& left, const Error& right) {
        const bool same_details =
            left.details && right.details ? *left.details == *right.details : left.details == right.details;
        return same_details && left.code == right.code && left.message == right.message &&
               left.hint == right.hint && left.where == right.where;
    }
};

template <class T>
using Result = std::expected<T, Error>;

[[nodiscard]] inline std::unexpected<Error> fail(ErrorCode code, std::string message, std::string hint = {},
                                                 std::optional<SourceRange> where = {}) {
    return std::unexpected(
        Error{.code = code, .message = std::move(message), .hint = std::move(hint), .where = where});
}

} // namespace quarry

/// Hands an error on to the caller. Errors are never exceptions. Only the standard library throws, see
/// guard.hpp.
#define QUARRY_CHECK(...)                                                                                    \
    do {                                                                                                     \
        if (auto checked_result = (__VA_ARGS__); !checked_result) {                                          \
            return std::unexpected(std::move(checked_result.error()));                                       \
        }                                                                                                    \
    } while (false)

/// Declares `name` with the value, or hands the error on.
#define QUARRY_TRY(name, ...)                                                                                \
    auto name##_result = (__VA_ARGS__);                                                                      \
    if (!name##_result)                                                                                      \
        return std::unexpected(std::move(name##_result.error()));                                            \
    auto name = std::move(*name##_result)

/// The same for a value that never changes.
#define QUARRY_TRY_CONST(name, ...)                                                                          \
    auto name##_result = (__VA_ARGS__);                                                                      \
    if (!name##_result)                                                                                      \
        return std::unexpected(std::move(name##_result.error()));                                            \
    const auto name = std::move(*name##_result)

/// Gives the value to something that exists already, or hands the error on.
#define QUARRY_ASSIGN(target, ...)                                                                           \
    do {                                                                                                     \
        auto assigned_result = (__VA_ARGS__);                                                                \
        if (!assigned_result)                                                                                \
            return std::unexpected(std::move(assigned_result.error()));                                      \
        (target) = std::move(*assigned_result);                                                              \
    } while (false)

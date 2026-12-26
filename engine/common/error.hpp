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

struct Error {
    ErrorCode code;
    std::string message;
    std::string hint{};
    std::optional<SourceRange> where{};

    friend bool operator==(const Error&, const Error&) = default;
};

template <class T>
using Result = std::expected<T, Error>;

[[nodiscard]] inline std::unexpected<Error> fail(ErrorCode code, std::string message, std::string hint = {},
                                                 std::optional<SourceRange> where = {}) {
    return std::unexpected(Error{code, std::move(message), std::move(hint), where});
}

} // namespace quarry

/// Hands an error on to the caller. Exceptions are not used, because the browser
/// build would become larger and slower with them.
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

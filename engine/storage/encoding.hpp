#pragma once

#include "engine/common/vector.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

/// Turns the values of one segment into few bytes and back. Nulls are not here:
/// they are taken out before. docs/internals/file-format.md describes every byte.
namespace quarry::storage {

/// The numbers are those in the file.
enum class Encoding : std::uint8_t {
    plain,              // one value after the other
    constant,           // one value for all rows
    run_length,         // each value with the number of rows in which it repeats
    frame_of_reference, // the distance to the smallest value, with as few bits as possible
    dictionary,         // each different value once, and its number for every row
};
inline constexpr std::size_t encoding_count = 5;
inline constexpr std::array<Encoding, encoding_count> all_encodings = {
    Encoding::plain, Encoding::constant, Encoding::run_length, Encoding::frame_of_reference,
    Encoding::dictionary};

[[nodiscard]] std::string_view name(Encoding encoding);

/// The estimate for an encoding that is not possible.
inline constexpr std::uint64_t no_estimate = UINT64_MAX;
using Estimates = std::array<std::uint64_t, encoding_count>;

struct EncodedValues {
    Encoding encoding = Encoding::plain;
    std::string bytes;
    /// How many bytes the writer expected for each encoding, by its number.
    Estimates estimates{};
    /// One bit for each encoding that was tried and turned out to be larger than
    /// expected or impossible.
    std::uint8_t rejected = 0;
};

/// Looks at a sample, tries the encoding that should be smallest, and goes on to
/// the next one if it was a mistake. Never larger than plain. The first `count`
/// values have to be there and must not be null.
[[nodiscard]] EncodedValues encode(const Vector& values, std::size_t count);

/// For tests: this encoding, or nothing if it cannot hold the values.
[[nodiscard]] std::expected<std::string, std::string_view> encode_as(Encoding encoding, const Vector& values,
                                                                     std::size_t count);

/// Values as they came out of the file. Without codes there is one entry for each
/// row, or one for all. With codes, `codes[row]` is the number of the entry.
struct DecodedValues {
    Vector entries;
    std::size_t entry_count = 0;
    std::shared_ptr<const std::vector<std::uint32_t>> codes;
};

/// Reads bytes that may be wrong. The error is the reason, as a part of a sentence.
/// Texts point into `bytes`, which `owner` keeps alive.
[[nodiscard]] std::expected<DecodedValues, std::string_view>
decode(const Type& type, Encoding encoding, std::string_view bytes, std::size_t count, Vector::Owner owner);

/// Whether a type can have this value: a day of the years 1 to 9999, a DECIMAL
/// without more digits than it may have, valid UTF-8.
[[nodiscard]] bool is_possible(const Type& type, const Vector& values, std::size_t count);

} // namespace quarry::storage

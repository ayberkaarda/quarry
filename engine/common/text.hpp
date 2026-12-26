#pragma once

#include "engine/common/types.hpp"
#include "engine/common/vector.hpp"

#include <expected>
#include <string>
#include <string_view>

/// Values as text and back.
namespace quarry {

/// A value, or the reason why the text is none, as a sentence without a full stop.
template <class T>
using Parsed = std::expected<T, std::string_view>;

/// What to do with more digits after the point than a DECIMAL has.
enum class ExtraDigits : std::uint8_t { round, refuse };

/// Reads a value of a type. T is the C++ type of `type`. Spaces around a value
/// are ignored unless the type is VARCHAR.
template <class T>
[[nodiscard]] Parsed<T> read_value(std::string_view text, const Type& type,
                                   ExtraDigits extra = ExtraDigits::round);

template <class T>
void write_value(std::string& out, const Type& type, const T& value);

/// A value for messages and results: NULL if it is null, texts without quotes.
[[nodiscard]] std::string to_text(const Vector& vector, std::size_t row);

/// A text as JSON, with its quotes.
[[nodiscard]] std::string json_text(std::string_view text);

[[nodiscard]] std::string lower_case(std::string_view text);
/// Ignores the case of the letters A to Z.
[[nodiscard]] bool same_name(std::string_view a, std::string_view b);
/// The candidate that is most like the name, or an empty text if none is close.
[[nodiscard]] std::string_view closest_name(std::string_view name,
                                            const std::vector<std::string_view>& candidates);

} // namespace quarry

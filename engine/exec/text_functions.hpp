#pragma once

#include "engine/common/vector.hpp"

#include <cstdint>
#include <string_view>

namespace quarry::exec {

/// % stands for any text and _ for one character.
[[nodiscard]] bool like(std::string_view text, std::string_view pattern);

/// Characters `begin` to `begin + length - 1`, counted from 1. A negative begin
/// counts from the end, and a negative length goes backwards.
[[nodiscard]] std::string_view substring(std::string_view text, std::int64_t begin, std::int64_t length);

/// Without spaces at both ends.
[[nodiscard]] std::string_view trim_spaces(std::string_view text);

/// Changes the letters A to Z only.
[[nodiscard]] std::string_view change_case(std::string_view text, bool upper, TextArena& arena);

} // namespace quarry::exec

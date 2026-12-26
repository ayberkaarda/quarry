#pragma once

#include "engine/common/bytes.hpp"
#include "engine/common/int128.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <compare>
#include <cstdint>
#include <string_view>

/// Order, equality and hashes of single values. NaN equals itself and is above
/// every other number, and both zeros are equal. So sorting and grouping agree
/// with the comparisons in SQL.
namespace quarry {

template <class T>
[[nodiscard]] constexpr std::weak_ordering order(const T& a, const T& b) {
    return a <=> b;
}
template <>
[[nodiscard]] inline std::weak_ordering order(const double& a, const double& b) {
    if (a < b)
        return std::weak_ordering::less;
    if (a > b)
        return std::weak_ordering::greater;
    if (a == b)
        return std::weak_ordering::equivalent;
    return std::isnan(a) <=> std::isnan(b);
}

template <class T>
[[nodiscard]] constexpr bool equal(const T& a, const T& b) {
    return a == b;
}
template <>
[[nodiscard]] inline bool equal(const double& a, const double& b) {
    return a == b || (std::isnan(a) && std::isnan(b));
}

[[nodiscard]] constexpr std::uint64_t mix(std::uint64_t a, std::uint64_t b) {
    const UInt128 product = multiply_words(a ^ 0x9e37'79b9'7f4a'7c15U, b ^ 0xd6e8'feb8'6659'fd93U);
    return product.low ^ product.high;
}

template <std::integral T>
[[nodiscard]] constexpr std::uint64_t hash(T value) {
    return mix(static_cast<std::uint64_t>(value), 0x2545'f491'4f6c'dd1dU);
}
[[nodiscard]] constexpr std::uint64_t hash(Int128 value) {
    return mix(value.low(), static_cast<std::uint64_t>(value.high()));
}
[[nodiscard]] inline std::uint64_t hash(double value) {
    if (value == 0)
        value = 0;
    return std::isnan(value) ? hash(std::uint64_t{0x7ff8} << 48U) : hash(std::bit_cast<std::uint64_t>(value));
}
/// The same on every machine, because files keep what was counted with it.
[[nodiscard]] inline std::uint64_t hash(std::string_view text) {
    std::uint64_t result = text.size();
    while (text.size() >= 8) {
        result = mix(result, load<std::uint64_t>(text));
        text.remove_prefix(8);
    }
    std::array<char, 8> rest{};
    std::ranges::copy(text, rest.begin());
    return mix(result, load<std::uint64_t>(rest.data()));
}

} // namespace quarry

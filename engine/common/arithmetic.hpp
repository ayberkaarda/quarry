#pragma once

#include "engine/common/int128.hpp"

#include <concepts>
#include <cstdint>
#include <optional>
#include <type_traits>

/// Arithmetic for the kernels. Every function writes its result and returns
/// whether it is wrong because it does not fit, so that a loop can collect the
/// answers without a branch.
namespace quarry::arithmetic {

template <class T>
concept Word = std::same_as<T, std::int32_t> || std::same_as<T, std::int64_t>;

template <Word T>
[[nodiscard]] constexpr T wrap_add(T a, T b) {
    using U = std::make_unsigned_t<T>;
    return static_cast<T>(static_cast<U>(a) + static_cast<U>(b));
}
template <Word T>
[[nodiscard]] constexpr T wrap_subtract(T a, T b) {
    using U = std::make_unsigned_t<T>;
    return static_cast<T>(static_cast<U>(a) - static_cast<U>(b));
}

template <Word T>
[[nodiscard]] constexpr bool add(T a, T b, T& result) {
    result = wrap_add(a, b);
    return (a < 0) == (b < 0) && (result < 0) != (a < 0);
}
template <Word T>
[[nodiscard]] constexpr bool subtract(T a, T b, T& result) {
    result = wrap_subtract(a, b);
    return (a < 0) != (b < 0) && (result < 0) != (a < 0);
}
[[nodiscard]] constexpr bool multiply(std::int32_t a, std::int32_t b, std::int32_t& result) {
    const std::int64_t wide = std::int64_t{a} * b;
    result = static_cast<std::int32_t>(wide);
    return result != wide;
}
[[nodiscard]] inline bool multiply(std::int64_t a, std::int64_t b, std::int64_t& result) {
#if defined(_MSC_VER) && defined(_M_X64)
    std::int64_t high = 0;
    result = _mul128(a, b, &high);
    return high != (result >> 63);
#else
    return __builtin_mul_overflow(a, b, &result);
#endif
}

[[nodiscard]] constexpr bool store(std::optional<Int128> value, Int128& result) {
    result = value.value_or(Int128());
    return !value.has_value();
}
[[nodiscard]] constexpr bool add(Int128 a, Int128 b, Int128& result) {
    return store(checked_add(a, b), result);
}
[[nodiscard]] constexpr bool subtract(Int128 a, Int128 b, Int128& result) {
    return store(checked_subtract(a, b), result);
}
[[nodiscard]] constexpr bool multiply(Int128 a, Int128 b, Int128& result) {
    return store(checked_multiply(a, b), result);
}

} // namespace quarry::arithmetic

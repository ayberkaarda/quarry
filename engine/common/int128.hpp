#pragma once

#include <compare>
#include <concepts>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#if defined(_MSC_VER) && defined(_M_X64)
#include <intrin.h>
#endif

namespace quarry {

struct UInt128 {
    std::uint64_t low = 0;
    std::uint64_t high = 0;

    friend constexpr bool operator==(UInt128, UInt128) = default;
    friend constexpr std::strong_ordering operator<=>(UInt128 a, UInt128 b) {
        return a.high != b.high ? a.high <=> b.high : a.low <=> b.low;
    }
};

/// The full product of two words, from four products of half words.
constexpr UInt128 multiply_words_portably(std::uint64_t a, std::uint64_t b) {
    constexpr std::uint64_t mask = 0xffff'ffffU;
    const std::uint64_t low = (a & mask) * (b & mask);
    const std::uint64_t left = (a >> 32U) * (b & mask) + (low >> 32U);
    const std::uint64_t right = (a & mask) * (b >> 32U) + (left & mask);
    return {(right << 32U) | (low & mask), (a >> 32U) * (b >> 32U) + (left >> 32U) + (right >> 32U)};
}

/// The full product of two words, with one instruction where the processor has it.
constexpr UInt128 multiply_words(std::uint64_t a, std::uint64_t b) {
#if defined(__SIZEOF_INT128__)
    __extension__ using Wide = unsigned __int128;
    const Wide product = static_cast<Wide>(a) * b;
    return {static_cast<std::uint64_t>(product), static_cast<std::uint64_t>(product >> 64U)};
#elif defined(_MSC_VER) && defined(_M_X64)
    if consteval {
        return multiply_words_portably(a, b);
    } else {
        UInt128 product;
        product.low = _umul128(a, b, &product.high);
        return product;
    }
#else
    return multiply_words_portably(a, b);
#endif
}

struct DivisionResult;

/// A signed number of 128 bits in two's complement. No operator wraps: what
/// does not fit is an empty result. MSVC has no such type of its own.
class Int128 {
  public:
    constexpr Int128() = default;
    template <std::signed_integral T>
    constexpr Int128(T value) // NOLINT(google-explicit-constructor): no value is lost
        : low_(static_cast<std::uint64_t>(static_cast<std::int64_t>(value))), high_(value < 0 ? -1 : 0) {}
    constexpr Int128(std::int64_t high, std::uint64_t low) : low_(low), high_(high) {}

    static constexpr Int128 min() { return {INT64_MIN, 0}; }
    static constexpr Int128 max() { return {INT64_MAX, UINT64_MAX}; }

    [[nodiscard]] constexpr std::uint64_t low() const { return low_; }
    [[nodiscard]] constexpr std::int64_t high() const { return high_; }
    [[nodiscard]] constexpr bool is_negative() const { return high_ < 0; }
    [[nodiscard]] constexpr bool fits_int64() const {
        return high_ == (static_cast<std::int64_t>(low_) < 0 ? -1 : 0);
    }

    /// The distance from zero, which also exists for the smallest number.
    [[nodiscard]] constexpr UInt128 magnitude() const {
        const auto high = static_cast<std::uint64_t>(high_);
        if (!is_negative())
            return {low_, high};
        return {~low_ + 1, ~high + (low_ == 0 ? 1U : 0U)};
    }
    static constexpr std::optional<Int128> from_magnitude(UInt128 value, bool negative) {
        constexpr std::uint64_t sign = std::uint64_t{1} << 63U;
        if (value.high >= sign && !(negative && value == UInt128{0, sign}))
            return std::nullopt;
        if (!negative)
            return Int128(static_cast<std::int64_t>(value.high), value.low);
        return Int128(static_cast<std::int64_t>(~value.high + (value.low == 0 ? 1U : 0U)), ~value.low + 1);
    }

    [[nodiscard]] double to_double() const;
    [[nodiscard]] std::string to_string() const;
    /// Digits with an optional sign, nothing else.
    static std::optional<Int128> parse(std::string_view text);

    friend constexpr bool operator==(Int128, Int128) = default;
    friend constexpr std::strong_ordering operator<=>(Int128 a, Int128 b) {
        return a.high_ != b.high_ ? a.high_ <=> b.high_ : a.low_ <=> b.low_;
    }

  private:
    std::uint64_t low_ = 0;
    std::int64_t high_ = 0;
};

/// The sum without everything above 128 bits.
[[nodiscard]] constexpr Int128 wrapping_add(Int128 a, Int128 b) {
    const std::uint64_t low = a.low() + b.low();
    const std::uint64_t carry = low < a.low() ? 1 : 0;
    const std::uint64_t high =
        static_cast<std::uint64_t>(a.high()) + static_cast<std::uint64_t>(b.high()) + carry;
    return {static_cast<std::int64_t>(high), low};
}

[[nodiscard]] constexpr std::optional<Int128> checked_add(Int128 a, Int128 b) {
    const Int128 sum = wrapping_add(a, b);
    // Only numbers of the same sign can leave the range, and then the sign changes.
    if (a.is_negative() == b.is_negative() && sum.is_negative() != a.is_negative())
        return std::nullopt;
    return sum;
}

[[nodiscard]] constexpr std::optional<Int128> checked_subtract(Int128 a, Int128 b) {
    const std::uint64_t low = a.low() - b.low();
    const std::uint64_t borrow = a.low() < b.low() ? 1 : 0;
    const auto high = static_cast<std::int64_t>(static_cast<std::uint64_t>(a.high()) -
                                                static_cast<std::uint64_t>(b.high()) - borrow);
    if (a.is_negative() != b.is_negative() && (high < 0) != a.is_negative())
        return std::nullopt;
    return Int128(high, low);
}

[[nodiscard]] constexpr std::optional<Int128> checked_negate(Int128 a) { return checked_subtract(0, a); }

[[nodiscard]] constexpr std::optional<Int128> checked_multiply(Int128 a, Int128 b) {
    const UInt128 x = a.magnitude();
    const UInt128 y = b.magnitude();
    if (x.high != 0 && y.high != 0)
        return std::nullopt;
    UInt128 product = multiply_words(x.low, y.low);
    const UInt128 cross = x.high != 0 ? multiply_words(x.high, y.low) : multiply_words(x.low, y.high);
    product.high += cross.low;
    if (cross.high != 0 || product.high < cross.low)
        return std::nullopt;
    return Int128::from_magnitude(product, a.is_negative() != b.is_negative());
}

/// Rounds towards zero. Empty for division by zero and for min / -1.
[[nodiscard]] std::optional<DivisionResult> checked_divide(Int128 a, Int128 b);

struct DivisionResult {
    Int128 quotient;
    Int128 remainder; // has the sign of the dividend

    friend bool operator==(const DivisionResult&, const DivisionResult&) = default;
};

} // namespace quarry

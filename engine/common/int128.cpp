#include "engine/common/int128.hpp"

#include <algorithm>
#include <bit>
#include <cmath>

namespace quarry {

namespace {

int leading_zeros(UInt128 value) {
    return value.high != 0 ? std::countl_zero(value.high) : 64 + std::countl_zero(value.low);
}

UInt128 shift_left_one(UInt128 value) { return {value.low << 1U, (value.high << 1U) | (value.low >> 63U)}; }

UInt128 subtract(UInt128 a, UInt128 b) {
    return {a.low - b.low, a.high - b.high - (a.low < b.low ? 1U : 0U)};
}

struct UnsignedDivision {
    UInt128 quotient;
    UInt128 remainder;
};

/// Long division bit by bit, over the bits that the dividend really has.
UnsignedDivision divide(UInt128 dividend, UInt128 divisor) {
    if (dividend.high == 0 && divisor.high == 0) {
        return {{dividend.low / divisor.low, 0}, {dividend.low % divisor.low, 0}};
    }
    UInt128 quotient;
    UInt128 remainder;
    for (int bit = 127 - leading_zeros(dividend); bit >= 0; --bit) {
        const auto place = static_cast<unsigned>(bit);
        const std::uint64_t word = place >= 64 ? dividend.high : dividend.low;
        // The remainder is smaller than the divisor, which is at most 2^127, so no bit is lost.
        remainder = shift_left_one(remainder);
        remainder.low |= (word >> (place % 64)) & 1U;
        if (remainder >= divisor) {
            remainder = subtract(remainder, divisor);
            (place >= 64 ? quotient.high : quotient.low) |= std::uint64_t{1} << (place % 64);
        }
    }
    return {quotient, remainder};
}

} // namespace

std::optional<DivisionResult> checked_divide(Int128 a, Int128 b) {
    if (b == Int128())
        return std::nullopt;
    const auto [quotient, remainder] = divide(a.magnitude(), b.magnitude());
    const auto signed_quotient = Int128::from_magnitude(quotient, a.is_negative() != b.is_negative());
    const auto signed_remainder = Int128::from_magnitude(remainder, a.is_negative());
    if (!signed_quotient || !signed_remainder)
        return std::nullopt;
    return DivisionResult{*signed_quotient, *signed_remainder};
}

double Int128::to_double() const {
    const UInt128 value = magnitude();
    // Two conversions would round twice. The upper 64 bits are converted instead,
    // and their last one records whether anything below them was lost.
    if (value.high != 0) {
        const auto drop = static_cast<unsigned>(64 - std::countl_zero(value.high));
        const std::uint64_t lost = drop == 64 ? value.low : value.low << (64 - drop);
        const std::uint64_t kept =
            drop == 64 ? value.high : (value.high << (64 - drop)) | (value.low >> drop);
        const double result =
            std::ldexp(static_cast<double>(kept | (lost != 0 ? 1U : 0U)), static_cast<int>(drop));
        return is_negative() ? -result : result;
    }
    const auto result = static_cast<double>(value.low);
    return is_negative() ? -result : result;
}

std::string Int128::to_string() const {
    UInt128 rest = magnitude();
    std::string text;
    do {
        const auto [quotient, remainder] = divide(rest, {10, 0});
        text.push_back(static_cast<char>('0' + remainder.low));
        rest = quotient;
    } while (rest != UInt128{});
    if (is_negative())
        text.push_back('-');
    std::ranges::reverse(text);
    return text;
}

std::optional<Int128> Int128::parse(std::string_view text) {
    const bool negative = text.starts_with('-');
    if (negative || text.starts_with('+'))
        text.remove_prefix(1);
    if (text.empty())
        return std::nullopt;
    Int128 value;
    for (const char digit : text) {
        if (digit < '0' || digit > '9')
            return std::nullopt;
        // Counts downwards, because there is one more negative number than positive ones.
        const auto shifted = checked_multiply(value, 10);
        if (!shifted)
            return std::nullopt;
        const auto next = checked_subtract(*shifted, digit - '0');
        if (!next)
            return std::nullopt;
        value = *next;
    }
    return negative ? value : checked_negate(value);
}

} // namespace quarry

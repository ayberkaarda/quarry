#pragma once

#include "engine/common/int128.hpp"

#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

namespace quarry::exec {

/// A sum of whole numbers that never overflows on the way: the value is
/// `low_ + wraps_ * 2^128`. There is only one way to write each value like this, so the
/// order of the numbers does not matter, and neither does how parts are put together.
class ExactSum {
  public:
    void add(Int128 value) {
        if (const auto next = checked_add(low_, value)) {
            low_ = *next;
        } else {
            low_ = wrapping_add(low_, value);
            wraps_ += value.is_negative() ? -1 : 1;
        }
    }
    void add(const ExactSum& other) {
        add(other.low_);
        wraps_ += other.wraps_;
    }

    /// Empty if the sum needs more than 128 bits.
    [[nodiscard]] std::optional<Int128> value() const {
        return wraps_ == 0 ? std::optional(low_) : std::nullopt;
    }
    /// Rounded once.
    [[nodiscard]] double to_double() const {
        if (wraps_ == 0)
            return low_.to_double();
        // Without the lowest 64 bits it fits. The last bit that stays says whether they had anything.
        const std::int64_t top = wraps_ - (low_.is_negative() ? 1 : 0);
        const std::uint64_t rest = static_cast<std::uint64_t>(low_.high()) | (low_.low() != 0 ? 1U : 0U);
        return Int128(top, rest).to_double() * 0x1p64;
    }

  private:
    Int128 low_;
    std::int64_t wraps_ = 0;
};

/// A sum of floating point numbers. If numbers that are finite would leave the range, what
/// is there so far moves to a second sum in units of 2^64. That one has room for every
/// possible number of rows, so only the total decides whether the result is infinite.
class RealSum {
  public:
    void add(double value) {
        const double next = near_ + value;
        if (is_finite(next) || !is_finite(near_) || !is_finite(value)) {
            near_ = next;
        } else {
            far_ += near_ * 0x1p-64;
            near_ = value;
        }
    }
    void add(const RealSum& other) {
        add(other.near_);
        far_ += other.far_;
    }

    [[nodiscard]] double total() const { return far_ == 0 ? near_ : scaled() * 0x1p64; }
    /// Finite for finite numbers, even if the total is not.
    [[nodiscard]] double average(std::int64_t count) const {
        const auto rows = static_cast<double>(count);
        return far_ == 0 ? near_ / rows : scaled() / rows * 0x1p64;
    }

  private:
    /// std::isfinite is a call for some compilers, and this runs for each row.
    static bool is_finite(double value) { return std::abs(value) <= std::numeric_limits<double>::max(); }
    [[nodiscard]] double scaled() const { return far_ + (near_ * 0x1p-64); }

    double near_ = 0;
    double far_ = 0;
};

} // namespace quarry::exec

#include "engine/exec/sums.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>
#include <vector>

using quarry::Int128;
using quarry::exec::ExactSum;
using quarry::exec::RealSum;

namespace {

/// Adds the values in some order, in several parts that are put together at the end.
template <class Sum, class T>
Sum add_in_parts(std::vector<T> values, std::mt19937& random) {
    std::ranges::shuffle(values, random);
    std::vector<Sum> parts(1 + (random() % 4));
    for (const T& value : values)
        parts[random() % parts.size()].add(value);
    Sum all;
    for (const Sum& part : parts)
        all.add(part);
    return all;
}

} // namespace

TEST_CASE("an exact sum does not depend on the order", "[sums]") {
    std::mt19937 random(5);
    const std::vector<Int128> ends = {Int128::max(), Int128::min(), Int128(1), Int128(-1), Int128(0)};
    for (int round = 0; round < 2'000; ++round) {
        std::vector<Int128> values;
        for (std::size_t count = random() % 9; count > 0; --count)
            values.push_back(ends[random() % ends.size()]);
        const auto times = [&](std::size_t index) {
            return static_cast<int>(std::ranges::count(values, ends[index]));
        };
        // max = 2^127 - 1 and min = -2^127
        const int halves = times(0) - times(1);
        const int ones = times(2) - times(3) - times(0);
        const auto sum = add_in_parts<ExactSum>(values, random);
        CHECK(sum.to_double() == (halves * 0x1p127) + ones);
        const bool fits = halves == 0 || (halves == 1 && ones < 0) || (halves == -1 && ones >= 0);
        REQUIRE(sum.value().has_value() == fits);
        if (halves == 0)
            CHECK(sum.value() == Int128(ones));
        if (halves == -1)
            CHECK((!fits || sum.value() == quarry::checked_add(Int128::min(), Int128(ones))));
    }
}

TEST_CASE("an exact sum is rounded once", "[sums]") {
    // Just above the middle between two numbers with 53 bits.
    ExactSum sum;
    for (int index = 0; index < 4; ++index)
        sum.add(Int128(0x4000'0000'0000'0000, 0));
    CHECK(sum.to_double() == 0x1p128);
    sum.add(Int128(0x800, 0));
    CHECK(sum.to_double() == 0x1p128);
    sum.add(Int128(1));
    CHECK(sum.to_double() == 0x1.0000000000001p128);
}

TEST_CASE("a sum of finite numbers is only infinite if the total is", "[sums]") {
    std::mt19937 random(6);
    for (int round = 0; round < 2'000; ++round) {
        std::vector<double> values;
        int units = 0;
        for (std::size_t count = 1 + (random() % 40); count > 0; --count) {
            const int value = static_cast<int>(random() % 3) - 1;
            units += value;
            values.push_back(value * 0x1p1023);
        }
        const auto count = static_cast<std::int64_t>(values.size());
        const auto sum = add_in_parts<RealSum>(values, random);
        CHECK(sum.total() == units * 0x1p1023);
        CHECK(std::isinf(sum.total()) == (std::abs(units) > 1));
        CHECK(sum.average(count) == static_cast<double>(units) / static_cast<double>(count) * 0x1p1023);
    }
}

TEST_CASE("infinity and NaN stay in a sum", "[sums]") {
    constexpr double most = std::numeric_limits<double>::max();
    constexpr double infinity = std::numeric_limits<double>::infinity();
    std::mt19937 random(7);
    for (int round = 0; round < 200; ++round) {
        CHECK(add_in_parts<RealSum>(std::vector{most, most, infinity, -most}, random).total() == infinity);
        CHECK(add_in_parts<RealSum>(std::vector{-most, -most, -infinity}, random).average(3) == -infinity);
        CHECK(
            std::isnan(add_in_parts<RealSum>(std::vector{infinity, most, most, -infinity}, random).total()));
        CHECK(std::isnan(add_in_parts<RealSum>(std::vector{most, most, std::nan("")}, random).total()));
    }
}

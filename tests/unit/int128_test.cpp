#include "engine/common/int128.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <random>
#include <string>

using quarry::checked_divide;
using quarry::Int128;

namespace {

constexpr std::string_view largest = "170141183460469231731687303715884105727";
constexpr std::string_view smallest = "-170141183460469231731687303715884105728";

/// Numbers of every length, because long ones alone nearly always overflow.
Int128 random_number(std::mt19937_64& random) {
    const auto width = static_cast<unsigned>(random() % 128);
    std::uint64_t high = random();
    std::uint64_t low = random();
    if (width < 64) {
        high = 0;
        low = width == 0 ? 0 : low >> (64 - width);
    } else {
        high = width == 64 ? 0 : high >> (128 - width);
    }
    const Int128 value(static_cast<std::int64_t>(high), low);
    return random() % 2 == 0 ? value : quarry::checked_negate(value).value();
}

} // namespace

TEST_CASE("the ends of the range", "[int128]") {
    CHECK(Int128::max().to_string() == largest);
    CHECK(Int128::min().to_string() == smallest);
    CHECK(Int128::parse(largest) == Int128::max());
    CHECK(Int128::parse(smallest) == Int128::min());
    CHECK_FALSE(Int128::parse("170141183460469231731687303715884105728"));
    CHECK_FALSE(Int128::parse("-170141183460469231731687303715884105729"));

    CHECK_FALSE(checked_add(Int128::max(), 1));
    CHECK_FALSE(checked_subtract(Int128::min(), 1));
    CHECK_FALSE(checked_negate(Int128::min()));
    CHECK_FALSE(checked_multiply(Int128::min(), -1));
    CHECK_FALSE(checked_divide(Int128::min(), -1));
    CHECK_FALSE(checked_divide(1, 0));
    CHECK(checked_multiply(Int128::min(), 1) == Int128::min());
    CHECK(checked_add(Int128::max(), Int128::min()) == Int128(-1));
    CHECK(checked_subtract(-1, Int128::min()) == Int128::max());
}

TEST_CASE("texts that are no numbers", "[int128]") {
    for (const std::string_view text : {"", "-", "+", "1a", " 1", "1 ", "--1", "1.0"}) {
        INFO(text);
        CHECK_FALSE(Int128::parse(text));
    }
    CHECK(Int128::parse("+007") == Int128(7));
    CHECK(Int128::parse("-0") == Int128(0));
}

TEST_CASE("division rounds towards zero", "[int128]") {
    CHECK(checked_divide(7, 2) == quarry::DivisionResult{3, 1});
    CHECK(checked_divide(-7, 2) == quarry::DivisionResult{-3, -1});
    CHECK(checked_divide(7, -2) == quarry::DivisionResult{-3, 1});
}

TEST_CASE("random numbers keep the laws of arithmetic", "[int128]") {
    std::mt19937_64 random(20261226); // NOLINT(bugprone-random-generator-seed): repeatable
    int products = 0;
    for (int round = 0; round < 20'000; ++round) {
        const Int128 a = random_number(random);
        const Int128 b = random_number(random);
        INFO(a.to_string() << " and " << b.to_string());
        REQUIRE(Int128::parse(a.to_string()) == a);
        if (const auto sum = checked_add(a, b))
            REQUIRE(checked_subtract(*sum, b) == a);
        if (b == Int128())
            continue;
        const auto division = checked_divide(a, b);
        REQUIRE(division);
        const auto product = checked_multiply(division->quotient, b);
        REQUIRE(product);
        REQUIRE(checked_add(*product, division->remainder) == a);
        REQUIRE(division->remainder.magnitude() < b.magnitude());
        if (const auto wide = checked_multiply(a, b)) {
            REQUIRE(checked_divide(*wide, b) == quarry::DivisionResult{a, 0});
            ++products;
        } else {
            // It was refused, so it must really be too large.
            REQUIRE(std::abs(a.to_double() * b.to_double()) >= 0x1p127 * (1 - 0x1p-50));
        }
    }
    CHECK(products > 5'000);
}

TEST_CASE("both products of two words are equal", "[int128]") {
    static_assert(quarry::multiply_words(UINT64_MAX, UINT64_MAX) == quarry::UInt128{1, UINT64_MAX - 1});
    static_assert(quarry::multiply_words_portably(UINT64_MAX, UINT64_MAX) ==
                  quarry::UInt128{1, UINT64_MAX - 1});
    std::mt19937_64 random(7); // NOLINT(bugprone-random-generator-seed): repeatable
    for (int round = 0; round < 10'000; ++round) {
        const std::uint64_t a = random() >> (random() % 64);
        const std::uint64_t b = random() >> (random() % 64);
        REQUIRE(quarry::multiply_words(a, b) == quarry::multiply_words_portably(a, b));
    }
}

TEST_CASE("conversion to double rounds once", "[int128]") {
    CHECK(Int128(-3).to_double() == -3.0);
    CHECK(Int128::max().to_double() == 0x1p127);
    CHECK(Int128::min().to_double() == -0x1p127);
    // 2^64 + 2^11 is exactly between two doubles, so the even one is right.
    // One more is nearer to the upper one, which is lost if 64 bits are rounded first.
    CHECK(Int128(1, 0x800).to_double() == 0x1p64);
    CHECK(Int128(1, 0x801).to_double() == 0x1.0000000000001p64);
}

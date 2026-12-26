// The parts of C++23 that the engine uses. If a compiler cannot do one of them,
// this file fails and not something in the middle of the engine.
#include "engine/common/error.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <bit>
#include <expected>
#include <format>
#include <mdspan>
#include <print>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace {

struct Node {
    int value = 1;
    template <class Self>
    auto&& get(this Self&& self) {
        return std::forward<Self>(self).value;
    }
};

constexpr int decided_at() {
    if consteval {
        return 1;
    } else {
        return 2;
    }
}

quarry::Result<int> half(int value) {
    if (value % 2 != 0)
        return quarry::fail(quarry::ErrorCode::conversion, std::format("{} is odd", value));
    return value / 2;
}

} // namespace

TEST_CASE("C++23 subset", "[features]") {
    CHECK(half(8).and_then(half).value() == 2);
    CHECK(half(6).and_then(half).error().message == "3 is odd");

    Node node;
    node.get() = 3;
    CHECK(std::as_const(node).get() == 3);
    static_assert(decided_at() == 1);
    CHECK(std::byteswap(0x0102U) == 0x02010000U);
    CHECK(std::to_underlying(quarry::ErrorCode::syntax) == 0);

    const std::array<int, 6> cells{1, 2, 3, 4, 5, 6};
    const std::mdspan grid(cells.data(), 2, 3);
    CHECK(grid[1, 2] == 6);

    std::string joined;
    for (const auto [index, value] : std::views::enumerate(cells | std::views::take(2))) {
        joined += std::format("{}:{} ", index, value);
    }
    CHECK(joined == "0:1 1:2 ");
    CHECK((std::views::iota(0, 4) | std::ranges::to<std::vector>()).size() == 4);

    std::println("");
}

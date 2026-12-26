#include "engine/exec/memory.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>
#include <utility>

using namespace quarry;
using namespace quarry::exec;

TEST_CASE("an operator gets what it was promised, whatever the others take") {
    MemoryBudget budget(1'000, 2); // a promise of 200 each
    std::optional<OperatorMemory> first;
    first.emplace(budget, "the first step");
    CHECK(first->promise() == 200);
    CHECK(first->available() == 800);
    CHECK_FALSE(first->take(801));
    CHECK(first->take(800));
    CHECK(budget.used() == 800);
    CHECK_FALSE(first->take(1));
    OperatorMemory second(budget, "the second step");
    CHECK(second.available() == 200);
    CHECK_FALSE(second.take(201));
    CHECK(second.take(150));
    CHECK(second.too_small(300).error().message == "the second step needs 300 bytes at once, and only 50 "
                                                   "bytes of the limit of 1000 bytes are left for it");
    second.give_back(150);
    CHECK_FALSE(first->take(1));
    first->give_back(700);
    CHECK(first->available() == 700);
    CHECK(second.available() == 800);
    CHECK(first->peak() == 800);
    first.reset();
    CHECK(budget.used() == 0);
    CHECK(second.available() == 1'000);
}

TEST_CASE("operators that were not expected get what is left") {
    MemoryBudget budget(900, 1); // a promise of 300
    const OperatorMemory expected(budget, "a");
    const OperatorMemory other(budget, "b");
    CHECK(other.promise() == 0);
    CHECK(other.available() == 600);
    CHECK(expected.available() == 900);
}

TEST_CASE("without a limit memory is only counted") {
    MemoryBudget budget(0, 3);
    OperatorMemory memory(budget, "a");
    CHECK_FALSE(memory.is_limited());
    CHECK(memory.take(std::uint64_t{1} << 40U));
    CHECK(memory.peak() == std::uint64_t{1} << 40U);
    memory.give_back(std::uint64_t{1} << 40U);
    CHECK(budget.used() == 0);
}

TEST_CASE("a claim gives everything back at its end") {
    MemoryBudget budget(1'000, 0);
    OperatorMemory memory(budget, "a");
    {
        MemoryClaim claim(memory);
        CHECK(claim.grow(400));
        CHECK_FALSE(claim.grow(601));
        CHECK(claim.bytes() == 400);
        MemoryClaim moved = std::move(claim);
        moved.shrink(100);
        CHECK(budget.used() == 300);
        MemoryClaim other(memory);
        CHECK(other.grow(50));
        other = std::move(moved);
        CHECK(other.bytes() == 300);
    }
    CHECK(budget.used() == 0);
}

TEST_CASE("sizes are written so that a limit of this size is enough") {
    CHECK(size_text(10'239) == "10239 bytes");
    CHECK(size_text(10'240) == "10 KB");
    CHECK(size_text(10'241) == "11 KB");
    CHECK(size_text(268'435'456) == "256 MB");
}

#include "engine/exec/partitions.hpp"
#include "engine/exec/spill_rows.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <numeric>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace quarry;
using namespace quarry::exec;

namespace {

/// Files in memory.
class MemoryFiles : public storage::SpillFiles {
  public:
    Result<std::unique_ptr<storage::SpillFile>> create() override { return std::make_unique<File>(); }

  private:
    class File : public storage::SpillFile {
      protected:
        Result<void> write_at(std::uint64_t offset, std::string_view bytes) override {
            const std::scoped_lock lock(mutex_);
            bytes_.resize(std::max(bytes_.size(), static_cast<std::size_t>(offset) + bytes.size()));
            bytes_.replace(static_cast<std::size_t>(offset), bytes.size(), bytes);
            return {};
        }
        Result<void> read_at(std::uint64_t offset, char* into, std::size_t count) const override {
            const std::scoped_lock lock(mutex_);
            bytes_.copy(into, count, static_cast<std::size_t>(offset));
            return {};
        }

      private:
        mutable std::mutex mutex_;
        std::string bytes_;
    };
};

/// A hash that belongs to this partition of four.
constexpr std::uint64_t hash_in(std::uint64_t partition, std::uint64_t row) {
    return (partition << 62U) | row;
}

const RowLayout& layout() {
    static const RowLayout result(16, {});
    return result;
}

/// Rows with these hashes.
Rows rows_of(OperatorMemory& memory, std::uint64_t partition, std::size_t count) {
    Rows rows(layout(), memory);
    REQUIRE(rows.reserve(count, 0));
    for (std::size_t row = 0; row < count; ++row)
        set(rows.add(), hash_offset, hash_in(partition, row));
    return rows;
}

} // namespace

TEST_CASE("the largest partition goes to the file first") {
    ExecuteOptions options;
    options.memory_limit = 1'000'000;
    options.spill_files = std::make_shared<MemoryFiles>();
    Execution execution(options, 1);
    OperatorMemory memory(execution.budget(), "a test");
    Partitions partitions(execution, memory, layout(), {0, 2}, 1);
    constexpr std::array<std::size_t, 4> counts = {300, 2'000, 10, 900};
    for (std::size_t partition = 0; partition < counts.size(); ++partition)
        REQUIRE(partitions.add(partition, rows_of(memory, partition, counts[partition])));
    for (const std::size_t next : {1U, 3U, 0U, 2U}) {
        CHECK_FALSE(partitions.all()[next].on_disk);
        const std::uint64_t before = memory.used();
        const auto more = partitions.spill_one();
        REQUIRE(more);
        CHECK(*more);
        CHECK(partitions.all()[next].on_disk);
        CHECK(partitions.all()[next].count() == counts[next]);
        CHECK(memory.used() <= before - counts[next] * layout().width());
    }
    const auto more = partitions.spill_one();
    REQUIRE(more);
    CHECK_FALSE(*more);
    CHECK(memory.used() == 0);
}

TEST_CASE("rows without room go to a file in small parts") {
    std::vector<std::size_t> parts;
    const auto add = [&](std::size_t begin, std::size_t count) -> Result<void> {
        CHECK(begin == std::accumulate(parts.begin(), parts.end(), std::size_t{0}));
        parts.push_back(count);
        return {};
    };
    REQUIRE(PassingMemory::for_each_part(600, {}, add));
    CHECK(parts == std::vector<std::size_t>{256, 256, 88});
    // At most 64 KB of texts, or one row.
    parts.clear();
    REQUIRE(
        PassingMemory::for_each_part(6, std::vector<std::size_t>{40'000, 25'536, 1, 65'535, 70'000, 5}, add));
    CHECK(parts == std::vector<std::size_t>{2, 2, 1, 1});
}

TEST_CASE("a long text that many rows share has one place in a file") {
    const std::string one(5'000, 'a');
    const std::string other(5'000, 'a');
    const std::string_view begin = std::string_view(one).substr(0, 3'000);
    TextPlaces places;
    CHECK(places.place_of(one) == std::pair{std::size_t{0}, true});
    CHECK(places.place_of(one) == std::pair{std::size_t{0}, false});
    CHECK(places.place_of(other) == std::pair{std::size_t{5'000}, true});
    CHECK(places.place_of(one) == std::pair{std::size_t{0}, false});
    CHECK(places.place_of(other) == std::pair{std::size_t{5'000}, false});
    CHECK(places.size() == 10'000);
    // The same bytes, but another text.
    CHECK(places.place_of(begin) == std::pair{std::size_t{10'000}, true});
    CHECK(places.size() == 13'000);
}

TEST_CASE("a worker gets on without any memory, and its rows are read back when there is some") {
    ExecuteOptions options;
    options.memory_limit = 100'000;
    options.spill_files = std::make_shared<MemoryFiles>();
    Execution execution(options, 1);
    OperatorMemory memory(execution.budget(), "a test");
    Partitions partitions(execution, memory, layout(), {0, 2}, 1);
    // As if other workers had all of it in blocks that they still fill.
    MemoryClaim others(memory);
    REQUIRE(others.grow(memory.available()));
    std::vector<std::uint64_t> hashes;
    for (std::uint64_t row = 0; row < 1'000; ++row)
        hashes.push_back(hash_in(row % 4, row));
    SafeWriter writer(partitions);
    REQUIRE(writer.add(hashes, {}, [&](PartitionWriter& to, std::size_t begin, std::size_t count) {
        CHECK(count <= PassingMemory::rows);
        for (std::size_t row = begin; row < begin + count; ++row)
            static_cast<void>(to.add(hashes[row]));
    }));
    REQUIRE(writer.hand_over_all());
    others.clear();
    CHECK(memory.used() == 0);
    std::uint64_t sum = 0;
    for (std::size_t partition = 0; partition < 4; ++partition) {
        CHECK_FALSE(partitions.all()[partition].on_disk);
        REQUIRE(partitions.read_back(partition));
        CHECK(partitions.all()[partition].spilled.empty());
        CHECK(partitions.all()[partition].count() == 250);
        for (const Rows& rows : partitions.all()[partition].rows)
            rows.for_each(
                [&](const std::byte* row) { sum += get<std::uint64_t>(row, hash_offset) & 0xffffU; });
    }
    CHECK(sum == 999 * 1'000 / 2);
    CHECK(memory.used() > 0);
}

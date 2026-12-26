#pragma once

#include "engine/common/column.hpp"
#include "engine/common/workers.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <functional>
#include <memory>
#include <utility>
#include <string>
#include <utility>
#include <vector>

/// What is known about the values of a column without reading it. The optimiser
/// estimates rows with it. docs/internals/statistics.md says how wrong it can be.
namespace quarry::storage {

/// Rows that are kept as a sample. With no more rows than this, the histogram and
/// the most common values are exact.
inline constexpr std::size_t statistics_sample = 16'384;
inline constexpr std::size_t histogram_parts = 64;
inline constexpr std::size_t most_common_values = 32;
/// Longer texts are cut in a histogram and are not listed as common values.
inline constexpr std::size_t statistics_text = 64;

struct ColumnStatistics {
    std::uint64_t nulls = 0;
    std::uint64_t distinct = 0; // an estimate; nulls do not count
    /// Values in the sample, which are never null.
    std::uint32_t sampled = 0;
    /// Between two neighbours lies the same share of the values. The first one is the
    /// smallest value of all and the last one the largest. Empty without a value.
    std::shared_ptr<const Column> histogram;
    /// The values that came most often in the sample, and how often. Only values that
    /// come more often than the average.
    std::shared_ptr<const Column> common;
    std::vector<std::uint32_t> common_counts;
};

struct TableStatistics {
    std::vector<ColumnStatistics> columns;
};
using StatisticsPtr = std::shared_ptr<const TableStatistics>;

/// Counts different values with 4,096 registers, which is wrong by 1.6 % on average.
/// The estimate is computed as in O. Ertl, "New cardinality estimation algorithms for
/// HyperLogLog sketches", 2017, which needs no correction for small numbers.
class DistinctCounter {
  public:
    void add(std::uint64_t hash);
    [[nodiscard]] std::uint64_t estimate() const;

  private:
    static constexpr unsigned bits = 12;
    std::array<std::uint8_t, std::size_t{1} << bits> registers_{};
};

/// Sees all rows of a table once. The result depends only on the rows and their order.
class StatisticsCollector {
  public:
    explicit StatisticsCollector(const std::vector<Type>& types);
    ~StatisticsCollector();
    StatisticsCollector(const StatisticsCollector&) = delete;
    StatisticsCollector(StatisticsCollector&&) = delete;
    StatisticsCollector& operator=(const StatisticsCollector&) = delete;
    StatisticsCollector& operator=(StatisticsCollector&&) = delete;

    void add(const DataChunk& chunk);
    /// The same for many chunks, a column for each worker.
    [[nodiscard]] Result<void> add(std::size_t count, const std::function<DataChunk(std::size_t)>& chunk,
                                   const WorkOptions& work);
    [[nodiscard]] StatisticsPtr finish() const;

  private:
    class ColumnCollector;

    /// Where rows go in the sample, and their numbers in the chunk.
    using Places = std::vector<std::pair<std::uint32_t, std::uint32_t>>;
    [[nodiscard]] Places choose(const SelectionVector& selection);

    std::vector<std::unique_ptr<ColumnCollector>> columns_;
    std::uint64_t rows_ = 0;
    std::uint64_t random_ = 0;
};

/// The longest beginning with at most `most` bytes that is whole characters.
[[nodiscard]] std::string_view cut_text(std::string_view text, std::size_t most);

} // namespace quarry::storage

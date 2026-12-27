#pragma once

#include "engine/exec/aggregates.hpp"
#include "engine/exec/partitions.hpp"
#include "engine/exec/pipeline.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

/// Puts rows with the same key together. Every worker does it for the rows that it sees, in a
/// small table of its own. When that is full, its groups go to partitions, so that a key can be
/// there several times. At the end each partition is put together by one worker.
namespace quarry::exec {

/// The groups of one kind of key, with the states of some aggregators.
class GroupBy {
  public:
    GroupBy(Execution& execution, std::string_view name, const std::vector<Type>& keys,
            std::vector<std::unique_ptr<Aggregator>> aggregators, const OperatorMemory* other = nullptr);

    class Table;
    class GroupSource;

    /// The groups after the last row. If the order is wanted, it is the one of the hashes, which
    /// depends on nothing but the keys.
    [[nodiscard]] Result<std::unique_ptr<Source>> groups(bool ordered);
    [[nodiscard]] const std::vector<std::unique_ptr<Aggregator>>& aggregators() const { return aggregators_; }
    [[nodiscard]] Partitions& partitions() { return partitions_; }
    [[nodiscard]] MemoryTrace trace() const;
    [[nodiscard]] const RowLayout& layout() const { return layout_; }
    [[nodiscard]] OperatorMemory& memory() { return memory_; }
    [[nodiscard]] const OperatorMemory& memory() const { return memory_; }

  private:
    [[nodiscard]] Result<void> compact(std::vector<Rows>& rows);
    [[nodiscard]] Result<std::size_t> match(const std::vector<Rows>& rows, RowDirectory& directory,
                                            std::vector<std::byte*>& all,
                                            std::vector<std::byte*>& into) const;
    /// The keys and then the aggregates. If somebody sees the order of the groups, a LIMIT may
    /// keep the chunk until the rows of the partition are gone. Then it needs its own texts.
    [[nodiscard]] Result<DataChunk> chunk_of(std::span<const std::byte* const> groups,
                                             bool copies_texts) const;

    Execution& execution_;
    std::size_t keys_;
    std::vector<std::unique_ptr<Aggregator>> aggregators_;
    RowLayout layout_;
    OperatorMemory memory_;
    Partitions partitions_;
    Execution::Collecting collecting_;
    std::atomic<std::uint64_t> spilled_later_ = 0; // bytes, by partitions that were split again
    std::atomic<std::uint64_t> partitions_later_ = 0;
};

/// The groups that one worker puts together.
class GroupBy::Table {
  public:
    /// The rows go to `partitions` at the end. `memory` is for the table. `to_file`: they go to a file.
    Table(const GroupBy& groups, Partitions& partitions, OperatorMemory& memory, bool to_file = false);
    ~Table();
    Table(const Table&) = delete;
    Table(Table&&) = delete;
    Table& operator=(const Table&) = delete;
    Table& operator=(Table&&) = delete;

    /// Finds or adds the groups of the selected rows and gives their aggregators the inputs. Null
    /// stands for an aggregator that gets nothing now.
    [[nodiscard]] Result<void> update(const std::vector<Vector>& keys,
                                      const std::vector<const Vector*>& inputs,
                                      const SelectionVector& selection);
    /// The same for groups from another table.
    [[nodiscard]] Result<void> absorb(std::span<std::byte* const> rows);
    /// One group that has seen no row.
    [[nodiscard]] Result<void> add_empty();
    /// Hands over all groups, and keeps no memory.
    [[nodiscard]] Result<void> finish();

  private:
    struct Passing;
    /// The table for rows without room. They are in a file after `flush`.
    [[nodiscard]] Table& passing();
    /// False if there is none. With `keeps_one` also if a single group would have to be handed over for it.
    [[nodiscard]] Result<bool> make_room(std::span<const std::uint64_t> hashes,
                                         std::span<const std::size_t> text_bytes, bool keeps_one = false);
    /// False if there is no room.
    [[nodiscard]] Result<bool> update_part(const std::vector<Vector>& keys,
                                           const std::vector<const Vector*>& inputs,
                                           const SelectionVector& selection,
                                           std::span<const std::size_t> text_bytes);
    void find(const std::vector<Vector>& keys, const SelectionVector& selection,
              std::span<const std::uint64_t> hashes);
    [[nodiscard]] Result<bool> absorb_part(std::span<std::byte* const> rows,
                                           std::span<const std::uint64_t> hashes,
                                           std::span<const std::size_t> text_bytes);
    [[nodiscard]] Result<void> flush();

    const GroupBy& groups_;
    Partitions& partitions_;
    OperatorMemory& memory_;
    bool to_file_;
    std::unique_ptr<Passing> passing_; // when it is needed for the first time
    RowDirectory directory_;
    PartitionWriter writer_;
    std::size_t largest_;           // rows in the directory
    std::uint64_t seen_ = 0;        // rows since the directory was empty
    std::uint64_t enough_bytes_;    // of the rows, before they are handed over
    std::byte* all_rows_ = nullptr; // the only group, if there are no keys
    // Kept from one chunk to the next.
    std::vector<std::byte*> rows_;
    std::vector<std::size_t> slots_;
    std::vector<std::uint32_t> open_;
    std::vector<std::uint32_t> compared_;
};

/// GROUP BY, DISTINCT and aggregates over all rows.
///
/// An aggregate with DISTINCT has a table of its own, whose keys are those of the group and the
/// argument. When all rows are there, each of its keys is one row for the aggregate. So one
/// large group is no more work for a single worker than many small ones.
class AggregateStage : public Stage {
  public:
    AggregateStage(Execution& execution, const bind::Aggregate& node, std::optional<std::size_t> step);

    [[nodiscard]] Result<SinkPtr> open(Worker& worker) override;
    [[nodiscard]] std::optional<std::size_t> step() const override { return step_; }
    /// After the last row. Pushes the groups into the next stage.
    [[nodiscard]] Result<void> finish(Stage& next, bool ordered);

    /// How many operators ask for memory.
    [[nodiscard]] static std::size_t operators(const bind::Aggregate& node);

  private:
    class AggregateSink;
    class DistinctStage;

    Execution& execution_;
    const bind::Aggregate& node_;
    std::optional<std::size_t> step_;
    GroupBy groups_;
    std::vector<std::unique_ptr<GroupBy>> distinct_; // for each call, or null
};

} // namespace quarry::exec

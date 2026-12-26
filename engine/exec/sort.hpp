#pragma once

#include "engine/exec/pipeline.hpp"
#include "engine/exec/rows.hpp"
#include "engine/exec/spill_pool.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

/// ORDER BY. Every worker sorts runs of a size that fits in the cache, and at the end the runs are
/// merged. Runs without room in memory go to a file.
namespace quarry::exec {

struct SortColumn {
    std::size_t column;
    bool descending = false;
    bool nulls_first = false;
};

/// How rows are compared. A row begins with a normalised key: bytes that have the order of the
/// first columns when they are compared from the left as numbers without a sign. Only
/// if they are the same, the columns behind a text are looked at, and the rest of the text.
class SortOrder {
  public:
    SortOrder(std::vector<SortColumn> columns, const std::vector<Type>& types);

    /// The key, the place of the row in the input, and all columns.
    [[nodiscard]] const RowLayout& layout() const { return layout_; }
    /// Writes the normalised keys of the selected rows, each `key_size` bytes long. They have
    /// to be zero before.
    void write_keys(const DataChunk& chunk, const SelectionVector& selection,
                    std::span<std::byte* const> rows) const;
    [[nodiscard]] std::size_t key_size() const { return key_size_; }
    [[nodiscard]] std::size_t place_offset() const { return key_size_; }

    /// A row, and the first bytes of its key as a number.
    struct Entry {
        std::uint64_t prefix;
        std::byte* row;
    };
    [[nodiscard]] static Entry entry(std::byte* row);
    /// Rows that are equal keep the order of the input.
    [[nodiscard]] bool before(const Entry& a, const Entry& b) const {
        return a.prefix != b.prefix ? a.prefix < b.prefix : before_behind_prefix(a.row, b.row);
    }

  private:
    [[nodiscard]] bool before_behind_prefix(const std::byte* a, const std::byte* b) const;

    std::vector<SortColumn> columns_;
    std::vector<std::size_t> offsets_; // of the columns in the normalised key
    std::size_t slow_;                 // the first column that is not completely in it
    std::size_t key_size_;
    RowLayout layout_;
};

class SortStage : public Stage {
  public:
    /// `most` is how many rows somebody needs, if not all. `hidden` columns at the end are only for the
    /// order.
    SortStage(Execution& execution, std::string_view name, std::vector<SortColumn> columns,
              const std::vector<Type>& types, std::optional<std::uint64_t> most,
              std::optional<std::size_t> step, std::size_t hidden = 0, const OperatorMemory* other = nullptr);
    ~SortStage() override;

    [[nodiscard]] Result<SinkPtr> open(Worker& worker) override;
    [[nodiscard]] std::optional<std::size_t> step() const override { return step_; }
    [[nodiscard]] std::size_t most_workers() const override { return memory_.most_workers(); }
    /// After the last row. Pushes the rows in their order into the next stage.
    [[nodiscard]] Result<void> finish(Stage& next);

  private:
    using Entry = SortOrder::Entry;
    class SortSink;
    class MemorySource;
    class FileSource;
    class RunReader;
    class RunWriter;

    /// Sorted rows, in memory or in a file.
    struct Run {
        std::shared_ptr<Rows> rows;
        std::vector<Entry> entries;
        MemoryClaim claim; // for the entries
        std::vector<Rows::Spilled> spilled;
        std::size_t count = 0;
    };

    void add(Run run);
    /// Writes one run to the file. False if none is in memory. `space` has `writer_bytes`.
    [[nodiscard]] Result<bool> spill_one(OperatorMemory& space);
    [[nodiscard]] Result<void> write(Run& run, OperatorMemory& space);
    [[nodiscard]] std::uint64_t writer_bytes() const;
    [[nodiscard]] static std::uint64_t largest_block(std::span<const Run> runs);
    [[nodiscard]] Result<void> merge_files();
    template <class Each, class Flush>
    [[nodiscard]] Result<void> merge(std::span<const Run> runs, OperatorMemory& memory, Each each,
                                     Flush flush);
    [[nodiscard]] DataChunk chunk_of(std::span<const std::byte* const> rows) const;

    Execution& execution_;
    SortOrder order_;
    std::size_t hidden_;
    std::optional<std::uint64_t> most_;
    std::optional<std::size_t> step_;
    OperatorMemory memory_;
    std::uint64_t block_bytes_; // of a run in a file, which is what a reader keeps in memory
    /// No row whose key begins with a larger number is needed.
    std::atomic<std::uint64_t> bound_ = UINT64_MAX;

    std::mutex mutex_; // for everything below
    std::condition_variable written_;
    std::size_t writing_ = 0; // workers that write to the file now
    std::vector<Run> runs_;
    SpillPool files_;
    std::size_t all_runs_ = 0;
    std::size_t spilled_runs_ = 0;
};

} // namespace quarry::exec

#pragma once

#include "engine/exec/pipeline.hpp"
#include "engine/exec/rows.hpp"

#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <utility>
#include <vector>

namespace quarry::exec {

/// The upper bits of the hash of a row choose its partition. The lower bits are left for hash
/// tables, so that the rows of a partition do not crowd in one part of a table. When a partition
/// is split again, the next bits are used.
struct PartitionBits {
    unsigned used = 0; // by the partitions around this one
    unsigned count = 0;

    [[nodiscard]] std::size_t partitions() const { return std::size_t{1} << count; }
    [[nodiscard]] std::size_t of(std::uint64_t hash) const {
        return count == 0 ? 0 : static_cast<std::size_t>((hash << used) >> (64U - count));
    }
    [[nodiscard]] PartitionBits next(unsigned bits) const { return {used + count, bits}; }
    /// The number of bits for a step with this memory.
    [[nodiscard]] static unsigned usual(const OperatorMemory& memory);
};

/// Rows in partitions, in memory or in a file. All workers add to them. When there is no more
/// memory, the largest partition goes to a file, and so do all rows that come to it later.
class Partitions {
  public:
    struct Partition {
        std::vector<Rows> rows;             // in memory
        std::vector<Rows::Spilled> spilled; // in the file
        bool on_disk = false;
        bool is_compacted_now = false;
        std::uint64_t enough = 0; // bytes, before it is worth to compact it again

        [[nodiscard]] std::uint64_t bytes() const;        // in memory
        [[nodiscard]] std::uint64_t spilled_cost() const; // what the others need to come back
        [[nodiscard]] std::size_t count() const;          // all rows
        [[nodiscard]] bool empty() const { return count() == 0; }
    };

    /// So many workers write to it at the same time.
    Partitions(const Execution& execution, OperatorMemory& memory, const RowLayout& layout,
               PartitionBits bits, std::size_t writers);
    ~Partitions();
    Partitions(const Partitions&) = delete;
    Partitions(Partitions&&) = delete;
    Partitions& operator=(const Partitions&) = delete;
    Partitions& operator=(Partitions&&) = delete;

    [[nodiscard]] const RowLayout& layout() const { return layout_; }
    [[nodiscard]] OperatorMemory& memory() const { return memory_; }
    [[nodiscard]] PartitionBits bits() const { return bits_; }
    [[nodiscard]] std::size_t writers() const { return writers_; }

    /// Before the first row: what makes the rows of a partition fewer when there are many. It may
    /// leave them as they are. Several workers call it at once.
    using Compact = std::function<Result<void>(std::vector<Rows>&)>;
    void set_compact(Compact compact, std::uint64_t from) {
        compact_ = std::move(compact);
        compact_from_ = from;
    }

    /// Adds rows of one partition. If it is on disk, they are written now.
    [[nodiscard]] Result<void> add(std::size_t partition, Rows rows);
    /// Writes the largest partition in memory to a file. False if none is in memory.
    [[nodiscard]] Result<bool> spill_one();
    /// Before the first row: all rows of this partition go to the file.
    void keep_on_disk(std::size_t partition) { partitions_[partition].on_disk = true; }

    /// After the last row. Nobody else may use it at the same time then.
    [[nodiscard]] std::vector<Partition>& all() { return partitions_; }

    /// What has gone to files so far.
    [[nodiscard]] std::uint64_t spilled_bytes() const;
    [[nodiscard]] std::uint64_t spilled_partitions() const;

  private:
    [[nodiscard]] Result<void> compact(std::unique_lock<std::mutex>& lock, Partition& partition);
    /// A file into which nobody writes now. This needs the lock.
    [[nodiscard]] Result<storage::SpillFile*> take_file();
    [[nodiscard]] Result<void> write(std::unique_lock<std::mutex>& lock, std::size_t partition,
                                     std::vector<Rows> rows);

    const Execution& execution_;
    OperatorMemory& memory_;
    const RowLayout& layout_;
    PartitionBits bits_;
    std::size_t writers_;
    Compact compact_;
    std::uint64_t compact_from_ = 0; // bytes
    mutable std::mutex mutex_;       // for everything below
    std::condition_variable written_;
    bool spilling_ = false;   // somebody writes a partition to make room
    std::size_t writing_ = 0; // workers that write to the file now
    std::vector<Partition> partitions_;
    // Writes to one file wait for each other in the system, so every worker that writes has its own.
    std::vector<std::unique_ptr<storage::SpillFile>> files_;
    std::vector<storage::SpillFile*> free_files_;
};

/// The rows that one worker adds to partitions. It keeps some for each of them, and
/// hands them over when they are enough or when memory is short.
class PartitionWriter {
  public:
    explicit PartitionWriter(Partitions& partitions);

    /// Makes room for rows with these hashes and as many bytes of texts. Moves other rows to
    /// files if it has to. False if even that does not help.
    [[nodiscard]] Result<bool> reserve(std::span<const std::uint64_t> hashes,
                                       std::span<const std::size_t> text_bytes);
    /// The same, but false as soon as memory is short.
    [[nodiscard]] bool try_reserve(std::span<const std::uint64_t> hashes,
                                   std::span<const std::size_t> text_bytes);
    /// One more row. There has to be room.
    [[nodiscard]] std::byte* add(std::uint64_t hash) {
        std::byte* const row = open_[partitions_.bits().of(hash)].add();
        set(row, hash_offset, hash);
        return row;
    }
    std::byte* add_copy(const std::byte* row) {
        return open_[partitions_.bits().of(get<std::uint64_t>(row, hash_offset))].add_copy(row);
    }
    [[nodiscard]] TextArena& texts(std::uint64_t hash) { return open_[partitions_.bits().of(hash)].texts(); }
    /// Hands over partitions that have become large. Only for rows to which nobody points.
    [[nodiscard]] Result<void> hand_over_large();
    [[nodiscard]] Result<void> hand_over_all();
    /// Everything in this writer.
    [[nodiscard]] std::uint64_t bytes() const;

  private:
    Partitions& partitions_;
    std::vector<Rows> open_;
    std::uint64_t large_; // bytes
    // Kept from one call to the next, to need no memory for each chunk.
    std::vector<std::size_t> rows_of_;
    std::vector<std::size_t> texts_of_;
};

/// Calls `function` with a list of rows after the other. Each of them is little work, so the
/// worker can be stopped in time.
template <class Function>
[[nodiscard]] Result<void> for_each_batch(const Rows& rows, const Worker& worker, Function&& function) {
    static constexpr std::size_t batch = 1'024;
    std::vector<std::byte*> some;
    some.reserve(std::min(batch, rows.count()));
    Result<void> done = worker.check();
    rows.for_each([&](std::byte* row) {
        if (!done)
            return;
        some.push_back(row);
        if (some.size() < batch)
            return;
        done = function(std::span<std::byte* const>(some));
        some.clear();
        if (done)
            done = worker.check();
    });
    QUARRY_CHECK(std::move(done));
    return some.empty() ? Result<void>() : function(std::span<std::byte* const>(some));
}

/// Gives rows one by one to `add` until memory is short, and then in smaller parts. `add(begin,
/// count)` returns false if it had no room for these rows.
template <class Add>
[[nodiscard]] Result<void> add_in_parts(std::size_t count, const OperatorMemory& memory,
                                        std::uint64_t row_bytes, Add&& add) {
    for (std::size_t begin = 0, size = count; begin < count;) {
        size = std::min(size, count - begin);
        QUARRY_TRY_CONST(done, add(begin, size));
        if (done) {
            begin += size;
        } else if (size == 1) {
            return memory.too_small(row_bytes);
        } else {
            size /= 2;
        }
    }
    return {};
}

} // namespace quarry::exec

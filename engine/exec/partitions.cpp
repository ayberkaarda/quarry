#include "engine/exec/partitions.hpp"

#include "engine/common/guard.hpp"

#include <algorithm>
#include <iterator>

namespace quarry::exec {

unsigned PartitionBits::usual(const OperatorMemory& memory) {
    // Each worker has a block for each partition.
    static constexpr std::uint64_t enough = std::uint64_t{8} * 1'024 * 1'024;
    return !memory.is_limited() || memory.promise() >= enough ? 6 : 4;
}

namespace {

std::uint64_t bytes_of(const std::vector<Rows>& rows) {
    std::uint64_t bytes = 0;
    for (const Rows& part : rows)
        bytes += part.bytes();
    return bytes;
}

} // namespace

std::uint64_t Partitions::Partition::bytes() const { return bytes_of(rows); }
std::uint64_t Partitions::Partition::spilled_cost() const {
    std::uint64_t bytes = 0;
    for (const Rows::Spilled& part : spilled)
        bytes += Rows::cost_of(part);
    return bytes;
}
std::uint64_t Partitions::Partition::largest_spilled() const {
    std::uint64_t largest = 0;
    for (const Rows::Spilled& part : spilled)
        largest = std::max(largest, Rows::cost_of(part));
    return largest;
}
std::size_t Partitions::Partition::count() const {
    std::size_t count = 0;
    for (const Rows& part : rows)
        count += part.count();
    for (const Rows::Spilled& part : spilled)
        count += part.count;
    return count;
}

Partitions::Partitions(const Execution& execution, OperatorMemory& memory, const RowLayout& layout,
                       PartitionBits bits, std::size_t writers)
    : execution_(execution), memory_(memory), layout_(layout), bits_(bits),
      unit_(std::clamp<std::uint64_t>(memory.promise() / 32, 1'024, 262'144)), writers_(writers),
      partitions_(bits.partitions()), files_(execution, memory) {}

Partitions::~Partitions() {
    execution_.free_parts(memory_.used(), partitions_.size(),
                          [this](std::size_t partition) { partitions_[partition].rows.clear(); });
}

Result<void> Partitions::write(std::unique_lock<std::mutex>& lock, std::size_t partition,
                               std::vector<Rows> rows) {
    QUARRY_TRY_CONST(to, files_.take());
    ++writing_;
    lock.unlock();
    std::vector<Rows::Spilled> done;
    // The others wait for this worker, whatever happens.
    Result<void> problem = guarded([&]() -> Result<void> {
        done.reserve(rows.size());
        for (Rows& part : rows) {
            QUARRY_TRY(written, std::move(part).write(*to, unit_, execution_.options().cancel));
            std::ranges::move(written, std::back_inserter(done));
        }
        return {};
    });
    rows.clear();
    lock.lock();
    --writing_;
    files_.give_back(to);
    written_.notify_all();
    QUARRY_CHECK(std::move(problem));
    std::vector<Rows::Spilled>& all = partitions_[partition].spilled;
    all.insert(all.end(), std::make_move_iterator(done.begin()), std::make_move_iterator(done.end()));
    return {};
}

Result<void> Partitions::add(std::size_t partition, Rows rows, bool to_file) {
    if (rows.count() == 0)
        return {};
    std::unique_lock lock(mutex_);
    Partition& into = partitions_[partition];
    std::vector<Rows> one;
    to_file = to_file || into.on_disk;
    std::vector<Rows>& list = to_file ? one : into.rows;
    list.push_back(std::move(rows));
    if (to_file)
        return write(lock, partition, std::move(one));
    return compact_ ? compact(lock, into) : Result<void>();
}

/// Only one worker does it for the same partition, and the others go on adding rows.
Result<void> Partitions::compact(std::unique_lock<std::mutex>& lock, Partition& partition) {
    if (partition.is_compacted_now)
        return {};
    const std::uint64_t before = partition.bytes();
    if (before < std::max(partition.enough, compact_from_))
        return {};
    partition.is_compacted_now = true;
    std::vector<Rows> rows = std::exchange(partition.rows, {});
    ++writing_;
    lock.unlock();
    Result<void> done = guarded([&] { return compact_(rows); });
    lock.lock();
    --writing_;
    written_.notify_all();
    partition.is_compacted_now = false;
    QUARRY_CHECK(std::move(done));
    // Next time when there are twice as many, so that the work for a row stays small.
    partition.enough = 2 * bytes_of(rows);
    if (partition.on_disk)
        return write(lock, static_cast<std::size_t>(&partition - partitions_.data()), std::move(rows));
    partition.rows.insert(partition.rows.end(), std::make_move_iterator(rows.begin()),
                          std::make_move_iterator(rows.end()));
    return {};
}

Result<bool> Partitions::spill_one() {
    std::unique_lock lock(mutex_);
    if (spilling_) {
        // Somebody makes room now, which is perhaps enough for everybody.
        written_.wait(lock, [this] { return !spilling_; });
        return true;
    }
    const auto largest = std::ranges::max_element(partitions_, {}, &Partition::bytes);
    if (largest->rows.empty()) {
        if (writing_ == 0)
            return false;
        // The rows that others write now give their memory back.
        written_.wait(lock);
        return true;
    }
    largest->on_disk = true;
    spilling_ = true;
    const auto done = guarded([&] {
        return write(lock, static_cast<std::size_t>(largest - partitions_.begin()),
                     std::exchange(largest->rows, {}));
    });
    spilling_ = false;
    written_.notify_all();
    QUARRY_CHECK(done);
    return true;
}

Result<void> Partitions::read_back(std::size_t partition) {
    Partition& mine = partitions_[partition];
    for (const Rows::Spilled& part : mine.spilled) {
        if (execution_.options().cancel.should_stop())
            return cancelled();
        Rows& rows = mine.rows.emplace_back(layout_, memory_);
        if (!rows.reserve_for(part))
            return memory_.too_small(Rows::cost_of(part));
        QUARRY_CHECK(rows.read(part));
    }
    mine.spilled.clear();
    return {};
}

std::uint64_t Partitions::spilled_partitions() const {
    const std::scoped_lock lock(mutex_);
    return static_cast<std::uint64_t>(std::ranges::count_if(
        partitions_, [](const Partition& partition) { return !partition.spilled.empty(); }));
}

// ---- writer

PartitionWriter::PartitionWriter(Partitions& partitions, OperatorMemory& memory)
    : partitions_(partitions), memory_(memory), large_(UINT64_MAX), rows_of_(partitions.bits().partitions()),
      texts_of_(partitions.bits().partitions()) {
    open_.reserve(partitions.bits().partitions());
    for (std::size_t index = 0; index < partitions.bits().partitions(); ++index)
        open_.emplace_back(partitions.layout(), memory);
    if (memory.is_limited()) {
        // What all workers keep for themselves is not more than half of what is promised.
        const std::uint64_t parts = 2 * partitions.writers() * open_.size();
        large_ = std::clamp<std::uint64_t>(memory.promise() / parts, 512, 1'048'576);
    }
}

bool PartitionWriter::try_reserve(std::span<const std::uint64_t> hashes,
                                  std::span<const std::size_t> text_bytes) {
    const PartitionBits bits = partitions_.bits();
    std::ranges::fill(rows_of_, 0);
    for (const std::uint64_t hash : hashes)
        ++rows_of_[bits.of(hash)];
    // Without a limit, texts are counted when they are there.
    const bool with_texts = memory_.is_limited() && !text_bytes.empty();
    if (with_texts) {
        std::ranges::fill(texts_of_, 0);
        for (std::size_t index = 0; index < hashes.size(); ++index)
            texts_of_[bits.of(hashes[index])] += text_bytes[index];
    }
    for (std::size_t index = 0; index < open_.size(); ++index) {
        if (rows_of_[index] > 0 && !open_[index].reserve(rows_of_[index], with_texts ? texts_of_[index] : 0))
            return false;
    }
    return true;
}

Result<bool> PartitionWriter::reserve(std::span<const std::uint64_t> hashes,
                                      std::span<const std::size_t> text_bytes) {
    bool own = true;
    while (!try_reserve(hashes, text_bytes)) {
        QUARRY_TRY_CONST(more, partitions_.spill_one());
        if (more)
            continue;
        if (!own)
            return false;
        own = false;
        QUARRY_CHECK(hand_over_all());
    }
    return true;
}

Result<void> PartitionWriter::hand_over_large() {
    if (large_ == UINT64_MAX)
        return {};
    for (std::size_t index = 0; index < open_.size(); ++index) {
        if (open_[index].bytes() < large_)
            continue;
        QUARRY_CHECK(
            partitions_.add(index, std::exchange(open_[index], Rows(partitions_.layout(), memory_))));
    }
    return {};
}

Result<void> PartitionWriter::hand_over_all(bool to_file) {
    for (std::size_t index = 0; index < open_.size(); ++index) {
        QUARRY_CHECK(partitions_.add(index, std::exchange(open_[index], Rows(partitions_.layout(), memory_)),
                                     to_file));
    }
    return {};
}

std::uint64_t PartitionWriter::bytes() const { return bytes_of(open_); }

} // namespace quarry::exec

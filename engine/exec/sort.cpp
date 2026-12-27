#include "engine/exec/sort.hpp"

#include "engine/common/guard.hpp"
#include "engine/exec/kernels.hpp"
#include "engine/exec/partitions.hpp"
#include "engine/exec/sorting.hpp"
#include "engine/exec/spill_rows.hpp"

#include <algorithm>
#include <bit>
#include <concepts>
#include <limits>
#include <numeric>
#include <utility>

namespace quarry::exec {

namespace {

/// The entries of a run of this size fit in the cache of a core.
constexpr std::size_t run_rows = 65'536;
/// The rows that one worker merges at once.
constexpr std::size_t merge_rows = 65'536;
/// With a limit, room is made for so many rows at once.
constexpr std::size_t careful_rows = PassingMemory::rows;
/// Nobody merges more runs from files at once, because each of them reads somewhere else.
constexpr std::size_t most_readers = 256;

/// The value as a number without a sign that has the same order.
template <class T>
std::uint64_t ordered_bits(T value) {
    if constexpr (std::is_same_v<T, double>) {
        if (value == 0)
            value = 0; // there are two zeros
        if (value != value)
            value = std::numeric_limits<double>::quiet_NaN();
        const auto bits = std::bit_cast<std::uint64_t>(value);
        static constexpr std::uint64_t sign = std::uint64_t{1} << 63U;
        return (bits & sign) != 0 ? ~bits : bits | sign;
    } else if constexpr (std::unsigned_integral<T>) {
        return value;
    } else {
        using Unsigned = std::make_unsigned_t<T>;
        // Half of all numbers more, so that the smallest one becomes zero.
        static constexpr Unsigned half = std::numeric_limits<Unsigned>::max() / 2 + 1;
        return static_cast<Unsigned>(static_cast<Unsigned>(value) + half);
    }
}

/// Bytes of a value in a key.
std::size_t normalised_size(const Type& type) {
    return dispatch(type.physical(), []<class T>() -> std::size_t { return sizeof(T); });
}

/// Writes the lowest `size` bytes of a number, the highest of them first.
void put_bytes(std::byte* to, std::uint64_t value, std::size_t size) {
    for (std::size_t index = size; index-- > 0; value >>= 8U)
        to[index] = static_cast<std::byte>(value & 0xffU);
}

} // namespace

// ---- order

SortOrder::SortOrder(std::vector<SortColumn> columns, const std::vector<Type>& types)
    : columns_(std::move(columns)), slow_(columns_.size()), key_size_(0), layout_(0, {}) {
    // One byte says whether it is null.
    for (std::size_t index = 0; index < columns_.size(); ++index) {
        const Type& type = types[columns_[index].column];
        offsets_.push_back(key_size_);
        if (type.physical() == PhysicalType::text) {
            slow_ = index;
            key_size_ = (key_size_ + 1 + 8 + 7) / 8 * 8;
            break;
        }
        key_size_ += 1 + normalised_size(type);
    }
    key_size_ = std::max<std::size_t>((key_size_ + 7) / 8 * 8, 8);
    layout_ = RowLayout(key_size_ + sizeof(std::uint64_t), types);
}

void SortOrder::write_keys(const DataChunk& chunk, const SelectionVector& selection,
                           std::span<std::byte* const> rows) const {
    for (std::size_t index = 0; index < offsets_.size(); ++index) {
        const SortColumn& column = columns_[index];
        const Vector& vector = chunk.columns[column.column];
        const std::size_t offset = offsets_[index];
        const auto null = std::byte{static_cast<unsigned char>(column.nulls_first ? 0 : 1)};
        const auto valid = std::byte{static_cast<unsigned char>(column.nulls_first ? 1 : 0)};
        const std::uint64_t flip = column.descending ? ~std::uint64_t{0} : 0;
        dispatch(vector.type().physical(), [&]<class T>() {
            const Reader<T> values(vector);
            const bool any_null = vector.has_validity();
            for (std::size_t number = 0; number < rows.size(); ++number) {
                const std::size_t row = selection[number];
                std::byte* const to = rows[number] + offset;
                if (any_null && !vector.is_valid(row)) {
                    *to = null;
                    continue; // the rest is zero
                }
                *to = valid;
                const T& value = values[row];
                if constexpr (std::is_same_v<T, std::string_view>) {
                    // A shorter text gets zeros. If they do not decide it, the texts are compared.
                    const std::size_t size = key_size_ - offset - 1;
                    for (std::size_t at = 0; at < size; ++at) {
                        const auto byte = at < value.size() ? static_cast<unsigned char>(value[at]) : 0U;
                        to[1 + at] = static_cast<std::byte>((byte ^ flip) & 0xffU);
                    }
                } else if constexpr (std::is_same_v<T, Int128>) {
                    put_bytes(to + 1, ordered_bits(value.high()) ^ flip, 8);
                    put_bytes(to + 9, value.low() ^ flip, 8);
                } else {
                    put_bytes(to + 1, ordered_bits(value) ^ flip, sizeof(T));
                }
            }
        });
    }
    if constexpr (std::endian::native == std::endian::little) {
        // From here on the bytes are compared as numbers.
        for (std::byte* const row : rows) {
            for (std::size_t word = 0; word < key_size_; word += 8)
                set(row, word, std::byteswap(get<std::uint64_t>(row, word)));
        }
    }
}

SortOrder::Entry SortOrder::entry(std::byte* row) { return {get<std::uint64_t>(row, 0), row}; }

bool SortOrder::before_behind_prefix(const std::byte* a, const std::byte* b) const {
    for (std::size_t word = 8; word < key_size_; word += 8) {
        const auto left = get<std::uint64_t>(a, word);
        const auto right = get<std::uint64_t>(b, word);
        if (left != right)
            return left < right;
    }
    for (std::size_t index = slow_; index < columns_.size(); ++index) {
        const SortColumn& column = columns_[index];
        const RowLayout::Field& field = layout_.field(column.column);
        const bool a_valid = get<std::uint8_t>(a, field.valid) != 0;
        const bool b_valid = get<std::uint8_t>(b, field.valid) != 0;
        if (!a_valid || !b_valid) {
            if (a_valid == b_valid)
                continue;
            return a_valid != column.nulls_first;
        }
        const std::weak_ordering order = dispatch(field.type.physical(), [&]<class T>() {
            return quarry::order<T>(get<T>(a, field.offset), get<T>(b, field.offset));
        });
        if (order != 0)
            return column.descending ? order > 0 : order < 0;
    }
    return get<std::uint64_t>(a, place_offset()) < get<std::uint64_t>(b, place_offset());
}

// ---- rows of one worker

class SortStage::SortSink : public Sink {
  public:
    SortSink(SortStage& stage, Worker& worker) : stage_(stage), worker_(worker), claim_(stage.memory_) {
        if (stage.memory_.is_limited())
            enough_bytes_ = stage.memory_.promise() / (2 * stage.execution_.threads());
        if (stage.most_ && *stage.most_ <= run_rows / 4)
            best_ = static_cast<std::size_t>(std::max<std::uint64_t>(*stage.most_, 1));
    }

    Result<void> push(DataChunk chunk) override {
        SelectionVector selection = chunk.selection;
        if (selection.empty())
            return {};
        std::vector<std::uint64_t> places(selection.count());
        std::iota(places.begin(), places.end(), places_.next(worker_, selection.count()));
        if (best_ != 0)
            leave_out(chunk, selection, places);
        const std::size_t most = stage_.memory_.is_limited() ? careful_rows : run_rows / 4;
        for (std::size_t begin = 0; begin < selection.count(); begin += most) {
            const std::size_t part = std::min(most, selection.count() - begin);
            QUARRY_CHECK(add(chunk, selection.part(begin, part),
                             std::span<const std::uint64_t>(places).subspan(begin, part)));
        }
        return {};
    }
    Result<void> finish() override { return seal(); }

  private:
    [[nodiscard]] auto less() const {
        return [&order = stage_.order_](const Entry& a, const Entry& b) { return order.before(a, b); };
    }

    /// Only the rows that could be among the best ones.
    void leave_out(const DataChunk& chunk, SelectionVector& selection, std::vector<std::uint64_t>& places) {
        const std::uint64_t bound = stage_.bound_.load(std::memory_order_relaxed);
        if (bound == UINT64_MAX)
            return;
        const std::size_t words = stage_.order_.key_size() / 8;
        keys_.assign(selection.count() * words, 0);
        std::vector<std::byte*> rows(selection.count());
        for (std::size_t index = 0; index < rows.size(); ++index)
            rows[index] = reinterpret_cast<std::byte*>(keys_.data() + index * words);
        stage_.order_.write_keys(chunk, selection, rows);
        std::vector<std::uint32_t> kept;
        kept.reserve(rows.size());
        for (std::size_t index = 0; index < rows.size(); ++index) {
            if (SortOrder::entry(rows[index]).prefix > bound)
                continue;
            places[kept.size()] = places[index];
            kept.push_back(static_cast<std::uint32_t>(selection[index]));
        }
        places.resize(kept.size());
        selection = SelectionVector::of(std::move(kept));
    }

    Result<void> add(const DataChunk& chunk, const SelectionVector& selection,
                     std::span<const std::uint64_t> places) {
        std::vector<std::size_t> sizes;
        if (stage_.memory_.is_limited() && !stage_.order_.layout().texts().empty()) {
            sizes.resize(selection.count());
            for (const Vector& column : chunk.columns)
                add_text_sizes(column, selection, sizes);
        }
        QUARRY_TRY_CONST(room, make_room(selection.count(), std::reduce(sizes.begin(), sizes.end())));
        if (room) {
            fill(*rows_, entries_, chunk, selection, places);
            return {};
        }
        return PassingMemory::for_each_part(
            selection.count(), sizes, [&](std::size_t begin, std::size_t count) {
                return write(chunk, selection.part(begin, count), places.subspan(begin, count));
            });
    }

    void fill(Rows& into, std::vector<Entry>& entries, const DataChunk& chunk,
              const SelectionVector& selection, std::span<const std::uint64_t> places) const {
        const RowLayout& layout = stage_.order_.layout();
        std::vector<std::byte*> rows(selection.count());
        for (std::size_t index = 0; index < rows.size(); ++index) {
            rows[index] = into.add();
            set(rows[index], stage_.order_.place_offset(), places[index]);
        }
        stage_.order_.write_keys(chunk, selection, rows);
        for (std::size_t column = 0; column < layout.fields().size(); ++column) {
            scatter(layout.field(column), chunk.columns[column], selection, rows,
                    [&](std::size_t /*index*/) -> TextArena& { return into.texts(); });
        }
        for (std::byte* const row : rows)
            entries.push_back(SortOrder::entry(row));
    }

    /// Rows without room are a run of their own in a file.
    Result<void> write(const DataChunk& chunk, const SelectionVector& selection,
                       std::span<const std::uint64_t> places) {
        QUARRY_CHECK(worker_.check());
        PassingMemory memory(stage_.memory_.name());
        Run run;
        run.rows = std::make_shared<Rows>(stage_.order_.layout(), memory.memory());
        fill(*run.rows, run.entries, chunk, selection, places);
        std::ranges::sort(run.entries, less());
        run.count = run.entries.size();
        QUARRY_CHECK(stage_.write(run));
        stage_.add(std::move(run));
        return {};
    }

    [[nodiscard]] bool try_room(std::size_t count, std::size_t text_bytes) {
        if (rows_ == nullptr)
            rows_ = std::make_shared<Rows>(stage_.order_.layout(), stage_.memory_);
        const std::size_t needed = entries_.size() + count;
        if (needed > entries_.capacity() || claim_.bytes() == 0) {
            const std::size_t capacity = std::max(needed, std::min(entries_.capacity() * 2, run_rows));
            const std::uint64_t before = claim_.bytes();
            if (!claim_.grow(sorting_cost<Entry>(capacity)))
                return false;
            entries_.reserve(capacity);
            claim_.shrink(before);
        }
        return rows_->reserve(count, text_bytes);
    }

    Result<bool> make_room(std::size_t count, std::size_t text_bytes) {
        if (best_ != 0 && entries_.size() >= std::max(best_ * 2, run_rows / 8))
            QUARRY_CHECK(keep_best());
        if (entries_.size() + count > run_rows || (rows_ != nullptr && rows_->bytes() > enough_bytes_))
            QUARRY_CHECK(seal());
        while (!try_room(count, text_bytes)) {
            QUARRY_TRY_CONST(more, stage_.spill_one());
            if (more)
                continue;
            if (entries_.empty())
                return false;
            QUARRY_CHECK(seal());
        }
        return true;
    }

    /// Forgets the rows that are not among the best ones of this worker.
    Result<void> keep_best() {
        QUARRY_CHECK(worker_.check());
        if (entries_.size() <= best_)
            return {};
        std::ranges::nth_element(entries_, entries_.begin() + static_cast<std::ptrdiff_t>(best_) - 1, less());
        entries_.resize(best_);
        // So many rows are at least as good, so nobody needs one that is certainly worse.
        std::uint64_t bound = stage_.bound_.load(std::memory_order_relaxed);
        while (
            entries_.back().prefix < bound &&
            !stage_.bound_.compare_exchange_weak(bound, entries_.back().prefix, std::memory_order_relaxed)) {
        }
        const RowLayout& layout = stage_.order_.layout();
        std::size_t text_bytes = 0;
        for (const Entry& entry : entries_)
            text_bytes += layout.text_bytes(entry.row);
        auto kept = std::make_shared<Rows>(layout, stage_.memory_);
        if (!kept->reserve(entries_.size(), text_bytes))
            return {}; // the memory comes back with the run
        for (Entry& entry : entries_)
            entry.row = kept->add_copy(entry.row);
        rows_ = std::move(kept);
        return {};
    }

    Result<void> seal() {
        if (entries_.empty())
            return {};
        if (best_ != 0)
            QUARRY_CHECK(keep_best());
        QUARRY_CHECK(sort_checked(entries_, less(), [this] { return worker_.check(); }));
        const std::size_t count = entries_.size();
        rows_->settle();
        claim_.shrink(claim_.bytes() - std::uint64_t{entries_.capacity()} * sizeof(Entry));
        stage_.add({.rows = std::exchange(rows_, nullptr),
                    .entries = std::exchange(entries_, {}),
                    .claim = std::exchange(claim_, MemoryClaim(stage_.memory_)),
                    .spilled = {},
                    .count = count});
        return {};
    }

    SortStage& stage_;
    Worker& worker_;
    RowPlaces places_;
    std::shared_ptr<Rows> rows_;
    std::vector<Entry> entries_;
    MemoryClaim claim_; // for the entries
    std::uint64_t enough_bytes_ = UINT64_MAX;
    std::size_t best_ = 0; // how many rows are needed, or 0 for all
    std::vector<std::uint64_t> keys_;
};

// ---- merge in memory

/// Merges runs, each of which has a current entry.
template <class Cursor>
class Merger {
  public:
    Merger(const SortOrder& order, std::vector<Cursor> cursors) : order_(order), heap_(std::move(cursors)) {
        std::ranges::make_heap(heap_, later());
    }
    [[nodiscard]] bool empty() const { return heap_.empty(); }
    /// The one with the first row of all.
    [[nodiscard]] Cursor& top() { return heap_.front(); }
    /// After the top one has gone on, or is at its end.
    void sink(bool at_end) {
        if (at_end) {
            std::swap(heap_.front(), heap_.back());
            heap_.pop_back();
        }
        const std::size_t size = heap_.size();
        for (std::size_t at = 0, child = 1; child < size; child = 2 * at + 1) {
            if (child + 1 < size && order_.before(heap_[child + 1].current(), heap_[child].current()))
                ++child;
            if (!order_.before(heap_[child].current(), heap_[at].current()))
                return;
            std::swap(heap_[at], heap_[child]);
            at = child;
        }
    }

  private:
    [[nodiscard]] auto later() const {
        return [this](const Cursor& a, const Cursor& b) { return order_.before(b.current(), a.current()); };
    }

    const SortOrder& order_;
    std::vector<Cursor> heap_;
};

/// Cuts all rows into ranges that different workers merge. The first row of a range comes after
/// all rows of the one before.
class SortStage::MemorySource : public Source {
  public:
    explicit MemorySource(SortStage& stage) : stage_(stage) {}

    /// Finds the ranges. There are more of them and more runs if there are more rows, so many workers
    /// do it.
    [[nodiscard]] Result<void> cut() {
        SortStage& stage = stage_;
        const WorkOptions work{stage.execution_.options().workers, stage.execution_.options().cancel};
        std::size_t rows = 0;
        for (const Run& run : stage.runs_)
            rows += run.count;
        const std::size_t ranges = std::max<std::size_t>(rows / merge_rows, 1);
        // Some rows at the same distance from each other, counted through all runs. So there are some,
        // however small each run is.
        std::vector<Entry> samples;
        static constexpr std::size_t samples_of_range = 32;
        const std::size_t distance = std::max<std::size_t>(rows / (ranges * samples_of_range), 1);
        std::size_t next = distance / 2;
        for (const Run& run : stage.runs_) {
            for (; next < run.count && ranges > 1; next += distance)
                samples.push_back(run.entries[next]);
            next -= std::min(next, run.count);
        }
        const auto less = [&](const Entry& a, const Entry& b) { return stage.order_.before(a, b); };
        QUARRY_CHECK(sort_checked(samples, less, [&] { return work.check(); }));
        begins_.resize(ranges + 1, std::vector<std::size_t>(stage.runs_.size()));
        firsts_.resize(ranges + 1);
        QUARRY_CHECK(quarry::run_tasks(work.workers, ranges, [&](std::size_t task) -> Result<void> {
            const std::size_t range = task + 1;
            QUARRY_CHECK(work.check());
            for (std::size_t run = 0; run < stage.runs_.size(); ++run) {
                const std::vector<Entry>& entries = stage.runs_[run].entries;
                begins_[range][run] = range == ranges
                                          ? entries.size()
                                          : static_cast<std::size_t>(
                                                std::ranges::lower_bound(
                                                    entries, samples[samples.size() * range / ranges], less) -
                                                entries.begin());
                firsts_[range] += begins_[range][run];
            }
            return {};
        }));
        return {};
    }

    [[nodiscard]] std::uint64_t morsels() const override { return firsts_.size() - 1; }
    [[nodiscard]] Result<std::unique_ptr<MorselWork>> open(Worker& worker, Sink& next,
                                                           const Stage& stage) override {
        return std::make_unique<Work>(*this, worker, next, stage);
    }

  private:
    struct Cursor {
        const Entry* at;
        const Entry* end;
        [[nodiscard]] const Entry& current() const { return *at; }
    };

    class Work : public MorselWork {
      public:
        Work(const MemorySource& source, const Worker& worker, Sink& next, const Stage& stage)
            : source_(source), worker_(worker), next_(next), stage_(stage) {}

        Result<void> run(std::uint64_t morsel) override {
            const SortStage& sort = source_.stage_;
            const auto range = static_cast<std::size_t>(morsel);
            std::size_t left = source_.firsts_[range + 1] - source_.firsts_[range];
            if (sort.most_) {
                const std::uint64_t first = std::min<std::uint64_t>(source_.firsts_[range], *sort.most_);
                left = static_cast<std::size_t>(std::min<std::uint64_t>(left, *sort.most_ - first));
            }
            std::vector<Cursor> cursors;
            for (std::size_t run = 0; run < sort.runs_.size(); ++run) {
                const Entry* const entries = sort.runs_[run].entries.data();
                const Cursor cursor{entries + source_.begins_[range][run],
                                    entries + source_.begins_[range + 1][run]};
                if (cursor.at != cursor.end)
                    cursors.push_back(cursor);
            }
            Merger<Cursor> merger(sort.order_, std::move(cursors));
            std::vector<const std::byte*> rows;
            while (left > 0 && stage_.wants_more()) {
                QUARRY_CHECK(worker_.check());
                rows.resize(std::min(left, sort.execution_.options().vector_size));
                left -= rows.size();
                for (const std::byte*& row : rows) {
                    Cursor& top = merger.top();
                    row = top.at->row;
                    ++top.at;
                    merger.sink(top.at == top.end);
                }
                // The rows stay until the end of the pipeline.
                QUARRY_CHECK(next_.push(sort.chunk_of(rows)));
            }
            return {};
        }

      private:
        const MemorySource& source_;
        const Worker& worker_;
        Sink& next_;
        const Stage& stage_;
    };

    SortStage& stage_;
    std::vector<std::vector<std::size_t>> begins_; // of each range in each run
    std::vector<std::size_t> firsts_;              // the place of the first row of a range in the result
};

// ---- merge from a file

/// Reads a run from its file, one block after the other.
class SortStage::RunReader {
  public:
    RunReader(const RowLayout& layout, OperatorMemory& memory, const Run& run)
        : layout_(&layout), memory_(&memory), run_(&run) {}

    /// Goes to the first row of the next block. The rows before are gone, unless somebody keeps
    /// `block()`. False at the end.
    [[nodiscard]] Result<bool> read() {
        rows_.reset();
        if (next_ == run_->spilled.size())
            return false;
        const Rows::Spilled& spilled = run_->spilled[next_++];
        rows_ = std::make_shared<Rows>(*layout_, *memory_);
        if (!rows_->reserve_for(spilled))
            return memory_->too_small(Rows::cost_of(spilled));
        QUARRY_CHECK(rows_->read(spilled));
        left_ = spilled.count;
        // There is one block, in which the rows lie next to each other.
        std::byte* first = nullptr;
        rows_->for_each([&](std::byte* row) { first = first == nullptr ? row : first; });
        entry_ = SortOrder::entry(first);
        return true;
    }
    /// False at the end of the block.
    [[nodiscard]] bool step() {
        if (--left_ == 0)
            return false;
        entry_ = SortOrder::entry(entry_.row + layout_->width());
        return true;
    }
    [[nodiscard]] const Entry& current() const { return entry_; }
    [[nodiscard]] const std::shared_ptr<Rows>& block() const { return rows_; }

  private:
    const RowLayout* layout_;
    OperatorMemory* memory_;
    const Run* run_;
    std::size_t next_ = 0; // block
    std::shared_ptr<Rows> rows_;
    std::size_t left_ = 0; // rows of the block, with the current one
    Entry entry_{};
};

std::uint64_t SortStage::largest_block(std::span<const Run> runs) {
    std::uint64_t largest = 1;
    for (const Run& run : runs) {
        for (const Rows::Spilled& block : run.spilled)
            largest = std::max(largest, Rows::cost_of(block));
    }
    return largest;
}

/// Gives the rows of runs in their order to `each`. Before a block goes away it calls `flush`.
template <class Each, class Flush>
Result<void> SortStage::merge(std::span<const Run> runs, OperatorMemory& memory, Each each, Flush flush) {
    std::vector<RunReader> readers;
    readers.reserve(runs.size());
    for (const Run& run : runs) {
        RunReader reader(order_.layout(), memory, run);
        QUARRY_TRY_CONST(any, reader.read());
        if (any)
            readers.push_back(std::move(reader));
    }
    Merger<RunReader> merger(order_, std::move(readers));
    while (!merger.empty()) {
        RunReader& top = merger.top();
        QUARRY_TRY_CONST(more, each(top.current().row));
        if (!more)
            return {};
        bool at_end = false;
        if (!top.step()) {
            QUARRY_CHECK(flush());
            QUARRY_TRY_CONST(any, top.read());
            at_end = !any;
        }
        merger.sink(at_end);
    }
    return {};
}

/// One worker reads all runs at the same time.
class SortStage::FileSource : public Source {
  public:
    explicit FileSource(SortStage& stage)
        : stage_(stage), space_(stage.memory_, stage.runs_.size() * largest_block(stage.runs_)) {}

    [[nodiscard]] std::uint64_t morsels() const override { return 1; }
    [[nodiscard]] Result<std::unique_ptr<MorselWork>> open(Worker& worker, Sink& next,
                                                           const Stage& stage) override {
        return std::make_unique<Work>(*this, worker, next, stage);
    }

  private:
    class Work : public MorselWork {
      public:
        Work(FileSource& source, const Worker& worker, Sink& next, const Stage& stage)
            : source_(source), worker_(worker), next_(next), stage_(stage) {}

        Result<void> run(std::uint64_t /*morsel*/) override {
            SortStage& sort = source_.stage_;
            std::uint64_t left = sort.most_.value_or(UINT64_MAX);
            std::vector<const std::byte*> rows;
            const auto flush = [&]() -> Result<void> {
                QUARRY_CHECK(worker_.check());
                if (rows.empty())
                    return {};
                QUARRY_CHECK(next_.push(sort.chunk_of(rows)));
                rows.clear();
                return {};
            };
            if (left == 0)
                return {};
            // The rows go on before `merge` is at its end, because their blocks end with it.
            return sort.merge(
                sort.runs_, source_.space_.memory(),
                [&](const std::byte* row) -> Result<bool> {
                    rows.push_back(row);
                    --left;
                    if (left == 0 || rows.size() == sort.execution_.options().vector_size)
                        QUARRY_CHECK(flush());
                    return left > 0 && stage_.wants_more();
                },
                flush);
        }

      private:
        FileSource& source_;
        const Worker& worker_;
        Sink& next_;
        const Stage& stage_;
    };

    SortStage& stage_;
    Workspace space_;
};

// ---- stage

SortStage::SortStage(Execution& execution, std::string_view name, std::vector<SortColumn> columns,
                     const std::vector<Type>& types, std::optional<std::uint64_t> most,
                     std::optional<std::size_t> step, std::size_t hidden, const OperatorMemory* other)
    : execution_(execution), order_(std::move(columns), types), hidden_(hidden), most_(most), step_(step),
      memory_(execution.budget(), name, other),
      block_bytes_(std::clamp<std::uint64_t>(memory_.promise() / 16, 1'024, 262'144)),
      files_(execution, memory_), collecting_(execution, *this) {}

SortStage::~SortStage() {
    execution_.free_parts(memory_.used(), runs_.size(), [this](std::size_t run) { runs_[run] = Run(); });
    for (Run& run : runs_)
        run.claim.free(std::move(run.entries));
}

Result<SinkPtr> SortStage::open(Worker& worker) { return std::make_unique<SortSink>(*this, worker); }

void SortStage::add(Run run) {
    const std::scoped_lock lock(mutex_);
    ++all_runs_;
    spilled_runs_ += run.rows == nullptr ? 1 : 0;
    runs_.push_back(std::move(run));
}

Result<bool> SortStage::spill_one() {
    Run run;
    {
        std::unique_lock lock(mutex_);
        const auto found =
            std::ranges::find_if(runs_, [](const Run& other) { return other.rows != nullptr; });
        if (found == runs_.end()) {
            if (writing_ == 0)
                return false;
            // Somebody else makes room now.
            written_.wait(lock);
            return true;
        }
        run = std::move(*found);
        runs_.erase(found);
        ++writing_;
    }
    auto done = guarded([&] { return write(run); });
    const std::scoped_lock lock(mutex_);
    --writing_;
    written_.notify_all();
    QUARRY_CHECK(std::move(done));
    ++spilled_runs_;
    runs_.push_back(std::move(run));
    return true;
}

namespace {

/// Goes through the rows of a run.
struct EntryCursor {
    std::span<const SortOrder::Entry> entries;

    [[nodiscard]] bool at_end() const { return entries.empty(); }
    [[nodiscard]] const std::byte* row() const { return entries.front().row; }
    void next() { entries = entries.subspan(1); }
};

} // namespace

/// Collects sorted rows in a block, and writes it when it is large enough. A row that does not fit in
/// is written from where it is.
class SortStage::RunWriter {
  public:
    RunWriter(const SortStage& stage, storage::SpillFile& file, OperatorMemory& space,
              std::vector<Rows::Spilled>& into)
        : stage_(stage), file_(file), space_(space), into_(into) {}

    Result<void> add(std::byte* row) {
        const RowLayout& layout = stage_.order_.layout();
        const std::size_t text_bytes = layout.text_bytes(row);
        if (rows_ && rows_->bytes() >= stage_.block_bytes_)
            QUARRY_CHECK(write());
        if (!rows_)
            rows_.emplace(layout, space_);
        if (!rows_->reserve(1, text_bytes)) {
            QUARRY_CHECK(write());
            rows_.emplace(layout, space_);
            if (!rows_->reserve(1, text_bytes)) {
                const Entry entry = SortOrder::entry(row);
                EntryCursor cursor{{&entry, 1}};
                QUARRY_TRY_CONST(
                    block, spill_rows(layout, file_, cursor, UINT64_MAX, stage_.execution_.options().cancel));
                into_.push_back(block);
                return {};
            }
        }
        rows_->add_copy(row);
        return {};
    }
    Result<void> write() {
        if (stage_.execution_.options().cancel.should_stop())
            return cancelled();
        if (rows_ && rows_->count() > 0) {
            QUARRY_TRY(blocks,
                       std::move(*rows_).write(file_, UINT64_MAX, stage_.execution_.options().cancel));
            std::ranges::move(blocks, std::back_inserter(into_));
        }
        rows_.reset();
        return {};
    }

  private:
    const SortStage& stage_;
    storage::SpillFile& file_;
    OperatorMemory& space_;
    std::vector<Rows::Spilled>& into_;
    std::optional<Rows> rows_;
};

Result<void> SortStage::write(Run& run) {
    QUARRY_TRY_CONST(file, files_.take());
    auto done = guarded([&]() -> Result<void> {
        EntryCursor cursor{run.entries};
        while (!cursor.at_end()) {
            QUARRY_TRY_CONST(
                block, spill_rows(order_.layout(), *file, cursor, block_bytes_, execution_.options().cancel));
            run.spilled.push_back(block);
        }
        return {};
    });
    files_.give_back(file);
    QUARRY_CHECK(std::move(done));
    run.rows.reset();
    auto entries = std::exchange(run.entries, {});
    run.claim.free(std::move(entries));
    return {};
}

/// Puts runs together until all that are left can be read at the same time.
Result<void> SortStage::merge_files() {
    while (true) {
        const std::uint64_t largest = largest_block(runs_);
        const std::uint64_t least = std::min<std::uint64_t>(runs_.size(), 2) * largest;
        QUARRY_TRY_CONST(room, execution_.make_room(memory_, least));
        if (!room)
            return memory_.too_small(least);
        const std::uint64_t free = memory_.available();
        if (runs_.size() <= std::min<std::uint64_t>(free / largest, most_readers))
            return {};
        const std::uint64_t writer = std::min(writer_bytes(), free - least);
        const auto count = static_cast<std::size_t>(
            std::min<std::uint64_t>({(free - writer) / largest, runs_.size(), most_readers}));
        Workspace reading(memory_, count * largest);
        Workspace writing(memory_, writer);
        std::ranges::sort(runs_, {}, &Run::count);
        Run merged;
        // No other worker runs now, and what is in the file already is not touched.
        QUARRY_TRY_CONST(file, files_.take());
        files_.give_back(file);
        RunWriter to(*this, *file, writing.memory(), merged.spilled);
        QUARRY_CHECK(merge(
            std::span<const Run>(runs_).first(count), reading.memory(),
            [&](std::byte* row) -> Result<bool> {
                QUARRY_CHECK(to.add(row));
                ++merged.count;
                return !most_ || merged.count < *most_;
            },
            []() -> Result<void> { return {}; }));
        QUARRY_CHECK(to.write());
        runs_.erase(runs_.begin(), runs_.begin() + static_cast<std::ptrdiff_t>(count));
        runs_.push_back(std::move(merged));
    }
}

DataChunk SortStage::chunk_of(std::span<const std::byte* const> rows) const {
    DataChunk chunk;
    chunk.size = rows.size();
    chunk.selection = SelectionVector::all(chunk.size);
    const std::size_t columns = order_.layout().fields().size() - hidden_;
    chunk.columns.reserve(columns);
    for (std::size_t column = 0; column < columns; ++column)
        chunk.columns.push_back(gather(order_.layout().field(column), rows));
    return chunk;
}

Result<void> SortStage::finish(Stage& next) {
    collecting_.end();
    if (spilled_runs_ == 0) {
        MemorySource source(*this);
        QUARRY_CHECK(source.cut());
        QUARRY_CHECK(execution_.run(source, next));
    } else {
        // The rest goes to the file too, so that all runs are read in the same way.
        while (true) {
            QUARRY_TRY_CONST(more, spill_one());
            if (!more)
                break;
        }
        QUARRY_CHECK(execution_.run_tasks(
            step_, 1, 1, [this](Worker& /*worker*/, std::uint64_t /*task*/) { return merge_files(); }));
        FileSource source(*this);
        QUARRY_CHECK(execution_.run(source, next));
    }
    if (execution_.tracer() != nullptr && step_) {
        execution_.tracer()->add(*step_, {.peak = memory_.peak(),
                                          .spilled = files_.bytes(),
                                          .partitions = all_runs_,
                                          .spilled_partitions = spilled_runs_});
    }
    return {};
}

} // namespace quarry::exec

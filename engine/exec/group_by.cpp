#include "engine/exec/group_by.hpp"

#include "engine/exec/evaluate.hpp"
#include "engine/exec/sorting.hpp"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <utility>

namespace quarry::exec {

namespace {

/// The most rows in the table of one worker. With its directory it fits in the cache of a core.
constexpr std::size_t most_local = 65'536;
constexpr std::size_t most_local_ever = std::size_t{1} << 20U;
constexpr std::size_t first_local = 512;
/// With a limit, room is made for so many rows at once, because each could be a new group.
constexpr std::size_t careful_rows = PassingMemory::rows;
/// So many bits of the hash can choose partitions. After that all hashes in a partition are the same.
constexpr unsigned most_bits = 56;
constexpr unsigned bits_of_split = 4;

/// Both zeros are the same key, but they are written in different ways. The order of the rows
/// must not decide which one the group gets.
Vector without_negative_zeros(Vector key, const SelectionVector& selection) {
    if (key.type().physical() != PhysicalType::real)
        return key;
    const double* const values = key.values<double>();
    bool any = false;
    selection.for_each([&](std::size_t row) {
        const double value = values[key.index(row)];
        any = any || (value == 0 && std::signbit(value));
    });
    if (!any)
        return key;
    const std::size_t size = key.is_constant() ? 1 : selection[selection.count() - 1] + 1;
    Vector result = Vector::create(key.type(), size);
    if (key.has_validity())
        std::copy_n(key.validity(), size, result.mutable_validity());
    // A row that is not selected may have anything, and minus zero plus zero is zero.
    std::ranges::transform(values, values + size, result.mutable_values<double>(),
                           [](double value) { return value + 0.0; });
    if (key.is_constant())
        result.set_constant();
    return result;
}

std::vector<Type> key_types(const bind::Aggregate& node) {
    std::vector<Type> types;
    types.reserve(node.groups.size());
    for (const bind::Expression& group : node.groups)
        types.push_back(group.type);
    return types;
}

std::vector<std::unique_ptr<Aggregator>> aggregators_of(const bind::Aggregate& node) {
    std::vector<std::unique_ptr<Aggregator>> result;
    result.reserve(node.calls.size());
    for (const bind::AggregateCall& call : node.calls)
        result.push_back(make_aggregator(call, call.argument ? call.argument->type : Type{}));
    return result;
}

RowLayout layout_of(const std::vector<Type>& keys,
                    const std::vector<std::unique_ptr<Aggregator>>& aggregators) {
    RowLayout layout(sizeof(std::uint64_t), keys);
    for (const auto& aggregator : aggregators)
        aggregator->place(layout);
    return layout;
}

std::uint64_t hash_of(const std::byte* row) { return get<std::uint64_t>(row, hash_offset); }

} // namespace

// ---- groups

GroupBy::GroupBy(Execution& execution, std::string_view name, const std::vector<Type>& keys,
                 std::vector<std::unique_ptr<Aggregator>> aggregators, const OperatorMemory* other)
    : execution_(execution), keys_(keys.size()), aggregators_(std::move(aggregators)),
      layout_(layout_of(keys, aggregators_)), memory_(execution.budget(), name, other),
      partitions_(execution, memory_, layout_, {0, keys.empty() ? 0 : PartitionBits::usual(memory_)},
                  execution.threads()),
      collecting_(execution, partitions_) {
    if (keys.empty())
        return;
    // Later more of the groups are in the cache at the same time, but more memory is in use until then.
    static constexpr std::uint64_t usual = std::uint64_t{2} * 1'024 * 1'024;
    partitions_.set_compact([this](std::vector<Rows>& rows) { return compact(rows); },
                            memory_.is_limited()
                                ? std::min(memory_.promise() / (2 * partitions_.bits().partitions()), usual)
                                : usual);
}

/// Finds the rows that belong to the same group. For each row, `into` gets the first one of its group.
Result<std::size_t> GroupBy::match(const std::vector<Rows>& rows, RowDirectory& directory,
                                   std::vector<std::byte*>& all, std::vector<std::byte*>& into) const {
    std::size_t groups = 0;
    for (const Rows& part : rows) {
        if (execution_.options().cancel.should_stop())
            return cancelled();
        part.for_each([&](std::byte* row) {
            const std::uint64_t hash = hash_of(row);
            auto slot = static_cast<std::size_t>(hash);
            std::byte* found = directory.walk(hash, slot);
            while (found != nullptr && !(hash_of(found) == hash && layout_.same(found, row, keys_))) {
                ++slot;
                found = directory.walk(hash, slot);
            }
            if (found == nullptr) {
                directory.put(slot, hash, row);
                found = row;
                ++groups;
            }
            all.push_back(row);
            into.push_back(found);
        });
    }
    return groups;
}

/// Puts the groups together that several workers have, or one worker several times.
Result<void> GroupBy::compact(std::vector<Rows>& rows) {
    std::size_t count = 0;
    for (const Rows& part : rows)
        count += part.count();
    RowDirectory directory(memory_);
    Claimed<std::pair<std::vector<std::byte*>, std::vector<std::byte*>>> places(memory_);
    if (rows.size() < 2 || !places.claim.grow(std::uint64_t{count} * 2 * sizeof(std::byte*)) ||
        !directory.reset(count))
        return {};
    auto& [all, into] = places.value;
    all.reserve(count);
    into.reserve(count);
    QUARRY_TRY_CONST(groups, match(rows, directory, all, into));
    if (groups > count / 2)
        return {};
    // Nothing has changed until here, and nothing changes without room for the result. A group can get
    // the text of MIN or MAX from each of its rows.
    std::size_t text_bytes = 0;
    if (!layout_.texts().empty()) {
        const bool from_all = std::ranges::any_of(
            aggregators_, [](const auto& aggregator) { return aggregator->keeps_text(); });
        for (std::size_t index = 0; index < count; ++index)
            text_bytes += from_all || all[index] == into[index] ? layout_.text_bytes(all[index]) : 0;
    }
    std::vector<Rows> result;
    if (!result.emplace_back(layout_, memory_).reserve(groups, text_bytes))
        return {};
    std::size_t kept = 0;
    std::vector<const std::byte*> from;
    for (std::size_t index = 0; index < count; ++index) {
        if (all[index] == into[index])
            continue;
        from.push_back(all[index]);
        into[kept++] = into[index];
    }
    into.resize(kept);
    for (const auto& aggregator : aggregators_)
        aggregator->combine(into, from, nullptr);
    if (execution_.options().cancel.should_stop())
        return cancelled();
    directory.for_each([&](const std::byte* row) { result[0].add_copy(row); });
    result[0].settle();
    rows = std::move(result);
    return {};
}

MemoryTrace GroupBy::trace() const {
    return {.peak = memory_.peak(),
            .spilled = partitions_.spilled_bytes() + spilled_later_.load(),
            .partitions = partitions_.bits().partitions() + partitions_later_.load(),
            .spilled_partitions = partitions_.spilled_partitions()};
}

// ---- table of one worker

struct GroupBy::Table::Passing {
    Passing(const GroupBy& groups, Partitions& partitions)
        : memory(partitions.memory().name()), table(groups, partitions, memory.memory(), true) {}
    PassingMemory memory;
    Table table;
};

GroupBy::Table::Table(const GroupBy& groups, Partitions& partitions, OperatorMemory& memory, bool to_file)
    : groups_(groups), partitions_(partitions), memory_(memory), to_file_(to_file), directory_(memory),
      writer_(partitions, memory), largest_(most_local), enough_bytes_(UINT64_MAX) {
    if (memory.is_limited()) {
        enough_bytes_ = std::max<std::uint64_t>(memory.promise() / (2 * partitions.writers()), 1);
        while (largest_ > 8 && RowDirectory::cost_of(largest_) > enough_bytes_ / 4)
            largest_ /= 2;
    }
}

GroupBy::Table::~Table() = default;

GroupBy::Table& GroupBy::Table::passing() {
    if (passing_ == nullptr)
        passing_ = std::make_unique<Passing>(groups_, partitions_);
    return passing_->table;
}

Result<void> GroupBy::Table::flush() {
    directory_.clear();
    seen_ = 0;
    all_rows_ = nullptr;
    return writer_.hand_over_all(to_file_);
}

Result<void> GroupBy::Table::finish() {
    if (passing_ != nullptr)
        QUARRY_CHECK(passing_->table.flush());
    QUARRY_CHECK(flush());
    directory_ = RowDirectory(memory_);
    return {};
}

Result<bool> GroupBy::Table::make_room(std::span<const std::uint64_t> hashes,
                                       std::span<const std::size_t> text_bytes, bool keeps_one) {
    // To hand over a single group helps nobody: its next rows would have to be put together with it later.
    const auto is_one = [&] { return keeps_one && directory_.count() == 1; };
    if (writer_.bytes() > enough_bytes_ && !is_one())
        QUARRY_CHECK(flush());
    seen_ += hashes.size();
    while (directory_.room() < hashes.size()) {
        const std::size_t now = directory_.count() + directory_.room();
        // If most rows have begun a group of their own, a larger table finds more rows of the same group,
        // which is less work than putting them together later.
        if (now >= largest_ && largest_ < most_local_ever && !memory_.is_limited() &&
            seen_ < 2 * directory_.count())
            largest_ *= 4;
        if (now < largest_ &&
            directory_.grow(std::max({now * 2, std::min(first_local, largest_), hashes.size()})))
            continue;
        if (is_one())
            return false;
        if (directory_.count() > 0) {
            QUARRY_CHECK(flush());
        } else if (!directory_.grow(hashes.size())) {
            return false;
        }
    }
    if (!memory_.is_limited() || writer_.try_reserve(hashes, text_bytes))
        return true;
    while (is_one()) {
        QUARRY_TRY_CONST(more, partitions_.spill_one());
        if (!more)
            return false;
        if (writer_.try_reserve(hashes, text_bytes))
            return true;
    }
    QUARRY_CHECK(flush());
    return writer_.reserve(hashes, text_bytes);
}

/// Fills `rows_` with the group of each selected row. Room for as many new ones is there.
void GroupBy::Table::find(const std::vector<Vector>& keys, const SelectionVector& selection,
                          std::span<const std::uint64_t> hashes) {
    const RowLayout& layout = groups_.layout_;
    const std::size_t count = hashes.size();
    if (keys.empty()) {
        if (all_rows_ == nullptr)
            all_rows_ = writer_.add(0);
        rows_.assign(count, all_rows_);
        return;
    }
    rows_.resize(count);
    slots_.resize(count);
    open_.resize(count);
    for (std::size_t index = 0; index < count; ++index) {
        slots_[index] = static_cast<std::size_t>(hashes[index]);
        open_[index] = static_cast<std::uint32_t>(index);
    }
    // Looking at all entries first lets the memory work on many of them at once.
    if (directory_.is_large()) {
        for (const std::uint64_t hash : hashes)
            directory_.prefetch_slot(hash);
        for (const std::uint64_t hash : hashes)
            directory_.prefetch_row(hash);
    }
    std::vector<std::uint32_t> added;
    while (!open_.empty()) {
        compared_.clear();
        added.clear();
        for (const std::uint32_t index : open_) {
            std::byte* row = directory_.walk(hashes[index], slots_[index]);
            if (row == nullptr) {
                row = writer_.add(hashes[index]);
                directory_.put(slots_[index], hashes[index], row);
                added.push_back(index);
            } else {
                compared_.push_back(index);
            }
            rows_[index] = row;
        }
        // The new keys are written first, because the others are perhaps equal to one of them.
        if (!added.empty()) {
            std::vector<std::byte*> rows(added.size());
            std::vector<std::uint32_t> chosen(added.size());
            for (std::size_t index = 0; index < added.size(); ++index) {
                rows[index] = rows_[added[index]];
                chosen[index] = static_cast<std::uint32_t>(selection[added[index]]);
            }
            const SelectionVector from = SelectionVector::of(std::move(chosen));
            for (std::size_t key = 0; key < keys.size(); ++key) {
                scatter(layout.field(key), keys[key], from, rows,
                        [&](std::size_t index) -> TextArena& { return writer_.texts(hashes[added[index]]); });
            }
        }
        open_.clear();
        for (std::size_t key = 0; key < keys.size(); ++key)
            keep_same(layout.field(key), keys[key], selection, rows_, compared_, open_);
        for (const std::uint32_t index : open_)
            ++slots_[index];
    }
}

Result<bool> GroupBy::Table::update_part(const std::vector<Vector>& keys,
                                         const std::vector<const Vector*>& inputs,
                                         const SelectionVector& selection,
                                         std::span<const std::size_t> text_bytes) {
    const std::vector<std::uint64_t> hashes = hash_rows(keys, selection);
    QUARRY_TRY_CONST(room, make_room(hashes, text_bytes));
    if (!room)
        return false;
    find(keys, selection, hashes);
    const Aggregator::Texts texts = [this](const std::byte* row) -> TextArena& {
        return writer_.texts(hash_of(row));
    };
    for (std::size_t index = 0; index < inputs.size(); ++index) {
        if (inputs[index] != nullptr)
            groups_.aggregators_[index]->update(rows_, *inputs[index], selection, texts);
    }
    return true;
}

Result<void> GroupBy::Table::add_empty() {
    const std::uint64_t hash = 0;
    QUARRY_TRY_CONST(room, make_room({&hash, 1}, {}));
    if (!room)
        return passing().add_empty();
    static_cast<void>(writer_.add(hash));
    return flush();
}

Result<void> GroupBy::Table::update(const std::vector<Vector>& keys, const std::vector<const Vector*>& inputs,
                                    const SelectionVector& selection) {
    if (!memory_.is_limited()) {
        QUARRY_TRY_CONST(done, update_part(keys, inputs, selection, {}));
        static_cast<void>(done); // there is always room
        return {};
    }
    std::vector<std::size_t> text_bytes;
    for (std::size_t begin = 0; begin < selection.count(); begin += careful_rows) {
        const SelectionVector part = selection.part(begin, std::min(careful_rows, selection.count() - begin));
        if (!groups_.layout_.texts().empty()) {
            text_bytes.assign(part.count(), 0);
            for (const Vector& key : keys)
                add_text_sizes(key, part, text_bytes);
            for (std::size_t index = 0; index < inputs.size(); ++index) {
                // An aggregator takes at most twice the size of a text.
                for (int time = 0;
                     time < 2 && inputs[index] != nullptr && groups_.aggregators_[index]->keeps_text();
                     ++time)
                    add_text_sizes(*inputs[index], part, text_bytes);
            }
        }
        QUARRY_TRY_CONST(done, update_part(keys, inputs, part, text_bytes));
        if (done)
            continue;
        QUARRY_CHECK(PassingMemory::for_each_part(
            part.count(), text_bytes, [&](std::size_t from, std::size_t count) -> Result<void> {
                QUARRY_CHECK(passing().update_part(keys, inputs, part.part(from, count), {}));
                return passing().flush();
            }));
    }
    return {};
}

Result<void> GroupBy::Table::absorb(std::span<std::byte* const> rows) {
    const RowLayout& layout = groups_.layout_;
    std::vector<std::uint64_t> hashes(rows.size());
    std::ranges::transform(rows, hashes.begin(), hash_of);
    std::vector<std::size_t> text_bytes(layout.texts().empty() ? 0 : rows.size());
    for (std::size_t index = 0; index < text_bytes.size(); ++index)
        text_bytes[index] = layout.text_bytes(rows[index]);
    const auto some_of = [](auto all, std::size_t begin, std::size_t count) {
        return all.empty() ? all : all.subspan(begin, count);
    };
    const std::span<const std::uint64_t> all_hashes = hashes;
    const std::span<const std::size_t> all_texts = text_bytes;
    for (std::size_t begin = 0; begin < rows.size(); begin += careful_rows) {
        const std::size_t size = std::min(careful_rows, rows.size() - begin);
        QUARRY_TRY_CONST(done, absorb_part(rows.subspan(begin, size), all_hashes.subspan(begin, size),
                                           some_of(all_texts, begin, size)));
        if (done)
            continue;
        QUARRY_CHECK(PassingMemory::for_each_part(
            size, some_of(all_texts, begin, size), [&](std::size_t from, std::size_t count) -> Result<void> {
                // Rows come from blocks with few of them, or with one. If each of these went to the file
                // alone, rows of the same group would never meet. With two of them there are fewer rows
                // each time.
                Table& table = passing();
                if (table.seen_ >= 2 && table.writer_.bytes() > PassingMemory::bytes)
                    QUARRY_CHECK(table.flush());
                QUARRY_TRY_CONST(done_now, table.absorb_part(rows.subspan(begin + from, count),
                                                             all_hashes.subspan(begin + from, count), {}));
                static_cast<void>(done_now); // there is no limit
                return {};
            }));
    }
    return {};
}

Result<bool> GroupBy::Table::absorb_part(std::span<std::byte* const> rows,
                                         std::span<const std::uint64_t> hashes,
                                         std::span<const std::size_t> text_bytes) {
    const RowLayout& layout = groups_.layout_;
    QUARRY_TRY_CONST(room, make_room(hashes, text_bytes, true));
    if (!room)
        return false;
    for (std::size_t index = 0; index < rows.size(); ++index) {
        const std::byte* const row = rows[index];
        const std::uint64_t hash = hashes[index];
        auto slot = static_cast<std::size_t>(hash);
        std::byte* found = directory_.walk(hash, slot);
        while (found != nullptr && !(hash_of(found) == hash && layout.same(found, row, groups_.keys_))) {
            ++slot;
            found = directory_.walk(hash, slot);
        }
        if (found == nullptr) {
            directory_.put(slot, hash, writer_.add_copy(row));
            continue;
        }
        for (const auto& aggregator : groups_.aggregators_)
            aggregator->combine({&found, 1}, {&row, 1}, &writer_.texts(hash));
    }
    return true;
}

// ---- groups of all workers

/// Puts one partition after the other together.
class GroupBy::GroupSource : public Source {
  public:
    GroupSource(GroupBy& groups, bool ordered) : groups_(groups), ordered_(ordered) {}

    [[nodiscard]] Result<void> prepare() {
        std::uint64_t rows = 0;
        std::uint64_t largest = 0;
        const auto look = [&] {
            rows = largest = 0;
            for (const Partitions::Partition& partition : groups_.partitions_.all()) {
                rows += partition.count();
                largest = std::max(largest, cost_of(partition));
            }
        };
        look();
        groups_.collecting_.end();
        // The partitions in memory make room for the ones that have to come back.
        while (groups_.memory_.is_limited() && groups_.memory_.available() < largest) {
            QUARRY_TRY_CONST(more, groups_.partitions_.spill_one());
            if (!more)
                break;
            look();
        }
        QUARRY_CHECK(groups_.execution_.make_room(groups_.memory_, largest));
        spaces_ = Workspace::for_workers(groups_.memory_, largest, groups_.execution_.workers_for(rows));
        return {};
    }

    [[nodiscard]] std::uint64_t morsels() const override { return groups_.partitions_.all().size(); }
    [[nodiscard]] std::size_t most_workers() const override { return spaces_.size(); }
    [[nodiscard]] Result<std::unique_ptr<MorselWork>> open(Worker& worker, Sink& next,
                                                           const Stage& stage) override;

  private:
    class Work;

    /// For a pointer to each row.
    [[nodiscard]] std::uint64_t places_cost(std::size_t rows) const {
        return ordered_ ? sorting_cost<const std::byte*>(rows)
                        : std::uint64_t{rows} * sizeof(const std::byte*);
    }
    [[nodiscard]] std::uint64_t cost_of(const Partitions::Partition& partition) const {
        const std::size_t rows = partition.count();
        return rows == 0 ? 0 : partition.spilled_cost() + RowDirectory::cost_of(rows) + places_cost(rows);
    }

    GroupBy& groups_;
    bool ordered_;
    std::vector<std::unique_ptr<Workspace>> spaces_; // by the number of the worker
};

class GroupBy::GroupSource::Work : public MorselWork {
  public:
    Work(GroupSource& source, Worker& worker, Sink& next, const Stage& stage)
        : source_(source), groups_(source.groups_), worker_(worker), next_(next), stage_(stage),
          space_(*source.spaces_[worker.number()]) {}

    Result<void> run(std::uint64_t morsel) override {
        return merge(groups_.partitions_.all()[static_cast<std::size_t>(morsel)], groups_.partitions_.bits());
    }

  private:
    /// The rows of a partition, and one for each group.
    struct Merged {
        explicit Merged(OperatorMemory& memory) : groups(memory) {}
        std::vector<Rows> rows;
        Claimed<std::vector<const std::byte*>> groups;
    };

    // NOLINTNEXTLINE(misc-no-recursion)
    Result<void> merge(Partitions::Partition& partition, PartitionBits bits) {
        if (partition.empty())
            return {};
        const std::size_t count = partition.count();
        Merged merged(space_.memory());
        RowDirectory directory(space_.memory());
        // One part comes from one table, so its keys are different.
        const bool different = partition.rows.size() + partition.spilled.size() == 1;
        const bool fits = space_.memory().available() >= source_.cost_of(partition) &&
                          merged.groups.claim.grow(source_.places_cost(count)) &&
                          (different || directory.reset(count));
        if (!fits)
            return split(partition, bits);
        merged.rows = std::exchange(partition.rows, {});
        for (const Rows::Spilled& part : partition.spilled) {
            QUARRY_CHECK(worker_.check());
            Rows& rows = merged.rows.emplace_back(groups_.layout_, space_.memory());
            if (!rows.reserve_for(part))
                return space_.memory().too_small(Rows::cost_of(part));
            QUARRY_CHECK(rows.read(part));
        }
        merged.groups.value.reserve(different ? count : 0);
        QUARRY_CHECK(combine(merged, directory, different));
        if (source_.ordered_) {
            const auto before = [&](const std::byte* a, const std::byte* b) {
                if (hash_of(a) != hash_of(b))
                    return hash_of(a) < hash_of(b);
                return groups_.layout_.order(a, b, groups_.keys_) < 0;
            };
            QUARRY_CHECK(sort_checked(merged.groups.value, before, [&] { return worker_.check(); }));
        }
        return push(merged);
    }

    Result<void> combine(Merged& merged, RowDirectory& directory, bool different) {
        for (const Rows& part : merged.rows) {
            QUARRY_CHECK(for_each_batch(part, worker_, [&](std::span<std::byte* const> rows) -> Result<void> {
                if (different) {
                    merged.groups.value.insert(merged.groups.value.end(), rows.begin(), rows.end());
                    return {};
                }
                into_.clear();
                from_.clear();
                for (std::byte* const row : rows) {
                    const std::uint64_t hash = hash_of(row);
                    auto slot = static_cast<std::size_t>(hash);
                    std::byte* found = directory.walk(hash, slot);
                    while (found != nullptr &&
                           !(hash_of(found) == hash && groups_.layout_.same(found, row, groups_.keys_))) {
                        ++slot;
                        found = directory.walk(hash, slot);
                    }
                    if (found == nullptr) {
                        directory.put(slot, hash, row);
                        merged.groups.value.push_back(row);
                    } else {
                        into_.push_back(found);
                        from_.push_back(row);
                    }
                }
                for (const auto& aggregator : groups_.aggregators_)
                    aggregator->combine(into_, from_, nullptr);
                return {};
            }));
        }
        return {};
    }

    /// Without enough memory a partition is put together in smaller ones, one after the other.
    // NOLINTNEXTLINE(misc-no-recursion)
    Result<void> split(Partitions::Partition& partition, PartitionBits bits) {
        const PartitionBits next = bits.next(bits_of_split);
        if (next.used + next.count > most_bits)
            return space_.memory().too_small(source_.cost_of(partition));
        Partitions parts(groups_.execution_, space_.memory(), groups_.layout_, next, 1);
        {
            Table table(groups_, parts, space_.memory());
            for (std::size_t index = 0; index < partition.rows.size(); ++index) {
                const Rows part = std::move(partition.rows[index]);
                QUARRY_CHECK(for_each_batch(
                    part, worker_, [&](std::span<std::byte* const> rows) { return table.absorb(rows); }));
            }
            partition.rows.clear();
            for (const Rows::Spilled& spilled : partition.spilled) {
                Rows part(groups_.layout_, space_.memory());
                if (!part.reserve_for(spilled)) {
                    QUARRY_CHECK(table.finish());
                    while (!part.reserve_for(spilled)) {
                        QUARRY_TRY_CONST(more, parts.spill_one());
                        if (!more)
                            return space_.memory().too_small(Rows::cost_of(spilled));
                    }
                }
                QUARRY_CHECK(part.read(spilled));
                QUARRY_CHECK(for_each_batch(
                    part, worker_, [&](std::span<std::byte* const> rows) { return table.absorb(rows); }));
            }
            QUARRY_CHECK(table.finish());
        }
        for (std::size_t index = 0; index < parts.all().size(); ++index) {
            // The later ones make room for this one.
            while (space_.memory().available() < source_.cost_of(parts.all()[index])) {
                Partitions::Partition mine = std::exchange(parts.all()[index], {});
                const auto more = parts.spill_one();
                parts.all()[index] = std::move(mine);
                QUARRY_CHECK(more);
                if (!*more)
                    break;
            }
            Partitions::Partition part = std::exchange(parts.all()[index], {});
            QUARRY_CHECK(merge(part, next));
        }
        groups_.spilled_later_ += parts.spilled_bytes();
        groups_.partitions_later_ += parts.all().size();
        return {};
    }

    Result<void> push(const Merged& merged) {
        const std::span<const std::byte* const> groups = merged.groups.value;
        const std::size_t vector_size = groups_.execution_.options().vector_size;
        for (std::size_t begin = 0; begin < groups.size() && stage_.wants_more(); begin += vector_size) {
            QUARRY_CHECK(worker_.check());
            const auto part = groups.subspan(begin, std::min(vector_size, groups.size() - begin));
            QUARRY_TRY(chunk, groups_.chunk_of(part, source_.ordered_));
            QUARRY_CHECK(next_.push(std::move(chunk)));
        }
        return {};
    }

    GroupSource& source_;
    GroupBy& groups_;
    Worker& worker_;
    Sink& next_;
    const Stage& stage_;
    Workspace& space_;
    std::vector<std::byte*> into_;
    std::vector<const std::byte*> from_;
};

Result<std::unique_ptr<MorselWork>> GroupBy::GroupSource::open(Worker& worker, Sink& next,
                                                               const Stage& stage) {
    return std::make_unique<Work>(*this, worker, next, stage);
}

Result<DataChunk> GroupBy::chunk_of(std::span<const std::byte* const> groups, bool copies_texts) const {
    DataChunk chunk;
    chunk.size = groups.size();
    chunk.selection = SelectionVector::all(chunk.size);
    chunk.columns.reserve(keys_ + aggregators_.size());
    for (std::size_t key = 0; key < keys_; ++key)
        chunk.columns.push_back(gather(layout_.field(key), groups));
    // The error of the first group, and not of the first aggregator, so that the size of a
    // chunk does not decide which one it is.
    std::optional<Aggregator::GroupError> problem;
    for (const auto& aggregator : aggregators_) {
        auto values = aggregator->finish(groups);
        if (values) {
            chunk.columns.push_back(std::move(*values));
        } else if (!problem || values.error().group < problem->group) {
            problem = std::move(values.error());
        }
    }
    if (problem)
        return std::unexpected(std::move(problem->error));
    for (Vector& column : chunk.columns) {
        if (copies_texts)
            column.copy_texts();
    }
    return chunk;
}

Result<std::unique_ptr<Source>> GroupBy::groups(bool ordered) {
    auto source = std::make_unique<GroupSource>(*this, ordered);
    QUARRY_CHECK(source->prepare());
    return source;
}

// ---- stage

std::size_t AggregateStage::operators(const bind::Aggregate& node) {
    return 1 + static_cast<std::size_t>(std::ranges::count_if(node.calls, &bind::AggregateCall::distinct));
}

AggregateStage::AggregateStage(Execution& execution, const bind::Aggregate& node,
                               std::optional<std::size_t> step)
    : execution_(execution), node_(node), step_(step),
      groups_(execution, "GROUP BY", key_types(node), aggregators_of(node)) {
    distinct_.resize(node.calls.size());
    for (std::size_t index = 0; index < node.calls.size(); ++index) {
        const bind::AggregateCall& call = node.calls[index];
        if (!call.distinct || !call.argument)
            continue;
        std::vector<Type> keys = key_types(node);
        keys.push_back(call.argument->type);
        distinct_[index] = std::make_unique<GroupBy>(
            execution, "DISTINCT", keys, std::vector<std::unique_ptr<Aggregator>>(), &groups_.memory());
    }
}

class AggregateStage::AggregateSink : public Sink {
  public:
    explicit AggregateSink(AggregateStage& stage)
        : stage_(stage), table_(stage.groups_, stage.groups_.partitions(), stage.groups_.memory()) {
        for (const auto& distinct : stage.distinct_) {
            distinct_.push_back(distinct == nullptr
                                    ? nullptr
                                    : std::make_unique<GroupBy::Table>(*distinct, distinct->partitions(),
                                                                       distinct->memory()));
        }
    }

    Result<void> push(DataChunk chunk) override {
        const SelectionVector& selection = chunk.selection;
        if (selection.empty())
            return {};
        const bind::Aggregate& node = stage_.node_;
        std::vector<Vector> keys;
        keys.reserve(node.groups.size() + 1);
        for (const bind::Expression& group : node.groups) {
            QUARRY_TRY(key, evaluate(group, chunk, selection));
            keys.push_back(without_negative_zeros(std::move(key), selection));
        }
        std::vector<Vector> inputs(node.calls.size());
        std::vector<const Vector*> plain(node.calls.size(), nullptr);
        for (std::size_t index = 0; index < inputs.size(); ++index) {
            if (const auto& argument = node.calls[index].argument)
                QUARRY_ASSIGN(inputs[index], evaluate(*argument, chunk, selection));
            if (distinct_[index] == nullptr)
                plain[index] = &inputs[index];
        }
        QUARRY_CHECK(table_.update(keys, plain, selection));
        for (std::size_t index = 0; index < inputs.size(); ++index) {
            if (distinct_[index] == nullptr)
                continue;
            // No aggregate looks at nulls.
            const Vector& input = inputs[index];
            const SelectionVector valid =
                input.has_validity() ? selection.where([&](std::size_t row) { return input.is_valid(row); })
                                     : selection;
            if (valid.empty())
                continue;
            keys.push_back(without_negative_zeros(input, valid));
            QUARRY_CHECK(distinct_[index]->update(keys, {}, valid));
            keys.pop_back();
        }
        return {};
    }
    Result<void> finish() override {
        QUARRY_CHECK(table_.finish());
        for (const auto& distinct : distinct_) {
            if (distinct != nullptr)
                QUARRY_CHECK(distinct->finish());
        }
        return {};
    }

  private:
    AggregateStage& stage_;
    GroupBy::Table table_;
    std::vector<std::unique_ptr<GroupBy::Table>> distinct_;
};

Result<SinkPtr> AggregateStage::open(Worker& /*worker*/) { return std::make_unique<AggregateSink>(*this); }

/// Takes the different arguments of one aggregate, with the keys of their groups in front.
class AggregateStage::DistinctStage : public Stage {
  public:
    DistinctStage(AggregateStage& stage, std::size_t call) : stage_(stage), call_(call) {}

    [[nodiscard]] Result<SinkPtr> open(Worker& /*worker*/) override {
        return std::make_unique<DistinctSink>(stage_.groups_, call_);
    }
    [[nodiscard]] std::optional<std::size_t> step() const override { return stage_.step_; }

  private:
    class DistinctSink : public Sink {
      public:
        DistinctSink(GroupBy& groups, std::size_t call)
            : table_(groups, groups.partitions(), groups.memory()), call_(call),
              calls_(groups.aggregators().size()) {}
        Result<void> push(DataChunk chunk) override {
            const Vector input = std::move(chunk.columns.back());
            chunk.columns.pop_back();
            std::vector<const Vector*> inputs(calls_, nullptr);
            inputs[call_] = &input;
            return table_.update(chunk.columns, inputs, chunk.selection);
        }
        Result<void> finish() override { return table_.finish(); }

      private:
        GroupBy::Table table_;
        std::size_t call_;
        std::size_t calls_;
    };

    AggregateStage& stage_;
    std::size_t call_;
};

Result<void> AggregateStage::finish(Stage& next, bool ordered) {
    MemoryTrace trace;
    const auto add = [&](const GroupBy& groups) {
        const MemoryTrace own = groups.trace();
        trace.peak = std::max(trace.peak, own.peak);
        trace.spilled += own.spilled;
        trace.partitions += own.partitions;
        trace.spilled_partitions += own.spilled_partitions;
    };
    for (std::size_t index = 0; index < distinct_.size(); ++index) {
        if (distinct_[index] == nullptr)
            continue;
        {
            DistinctStage stage(*this, index);
            QUARRY_TRY_CONST(values, distinct_[index]->groups(false));
            QUARRY_CHECK(execution_.run(*values, stage));
        }
        add(*distinct_[index]);
        distinct_[index].reset();
    }
    if (node_.groups.empty()) {
        // There is one group, even without a row.
        const std::vector<Partitions::Partition>& all = groups_.partitions().all();
        if (all[0].empty()) {
            GroupBy::Table table(groups_, groups_.partitions(), groups_.memory());
            QUARRY_CHECK(table.add_empty());
        }
    }
    QUARRY_TRY_CONST(source, groups_.groups(ordered));
    QUARRY_CHECK(execution_.run(*source, next));
    if (execution_.tracer() != nullptr && step_) {
        add(groups_);
        execution_.tracer()->add(*step_, trace);
    }
    return {};
}

} // namespace quarry::exec

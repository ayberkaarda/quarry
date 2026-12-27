#include "engine/exec/join.hpp"

#include "engine/exec/evaluate.hpp"
#include "engine/exec/execute.hpp"
#include "engine/exec/kernels.hpp"
#include "engine/exec/sorting.hpp"
#include "engine/opt/failure.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <numeric>
#include <utility>

namespace quarry::exec {

namespace {

using bind::JoinKind;

/// With a limit, room is made for so many rows at once.
constexpr std::size_t careful_rows = PassingMemory::rows;
/// So many bits of the hash can choose partitions. After that all hashes in a partition are the same.
constexpr unsigned most_bits = 56;
constexpr unsigned bits_of_split = 4;
/// The place of a row that comes after all others.
constexpr std::int64_t last_place = std::numeric_limits<std::int64_t>::max();

enum class Answer : std::uint8_t { no, unknown, yes };

/// Splits the comparison of an IN into its sides, if each uses only one input.
std::optional<bind::JoinKey> key_of_member(const bind::Plan& plan) {
    const auto& join = std::get<bind::Join>(plan.node);
    if (!join.member || !join.keys.empty() || !join.conditions.empty() ||
        join.member->operation != bind::Operation::equal) {
        return std::nullopt;
    }
    const std::size_t width = plan.inputs[0]->columns.size();
    bind::JoinKey key{join.member->arguments[0], join.member->arguments[1]};
    bool split = true;
    bind::for_each_column(key.left, [&](const bind::Expression& column) { split &= column.index < width; });
    bind::for_each_column(key.right, [&](bind::Expression& column) {
        split &= column.index >= width;
        column.index -= width;
    });
    return split ? std::optional(std::move(key)) : std::nullopt;
}

bool gives_pairs(JoinKind kind) {
    return kind == JoinKind::inner || kind == JoinKind::left || kind == JoinKind::full ||
           kind == JoinKind::single;
}

/// Whether no key of a row is null.
bool has_all(const std::vector<Vector>& keys, std::size_t row) {
    return std::ranges::all_of(keys, [&](const Vector& key) { return key.is_valid(row); });
}

std::byte* next_same(const std::byte* row) { return get<std::byte*>(row, JoinShape::same_offset); }
std::uint64_t right_place(const std::byte* row) {
    return get<std::uint64_t>(row, JoinShape::right_place_offset);
}
std::atomic_ref<std::uint8_t> used(std::byte* row) {
    return std::atomic_ref<std::uint8_t>(*reinterpret_cast<std::uint8_t*>(row + JoinShape::used_offset));
}

} // namespace

// ---- shape

JoinShape::JoinShape(const bind::Plan& plan, bool ordered)
    : node(std::get<bind::Join>(plan.node)), keys(node.keys), gives_pairs(exec::gives_pairs(node.kind)),
      keeps_left(gives_pairs && node.kind != JoinKind::inner), ordered(ordered),
      right_ordered(HashJoin::orders_right(node, ordered)), left_width(plan.inputs[0]->columns.size()),
      right_width(plan.inputs[1]->columns.size()), left_types(types_of(plan.inputs[0]->columns)),
      output_types(types_of(plan.columns)) {
    if (auto key = key_of_member(plan)) {
        keys = {std::move(*key)};
        member_is_key = true;
    }
    const std::vector<Type> all_right = types_of(plan.inputs[1]->columns);
    std::map<std::size_t, std::size_t> fields_of_left;
    std::map<std::size_t, std::size_t> fields_of_right;
    std::vector<Type> left_fields;
    std::vector<Type> right_fields;
    const auto left_place = [&](std::size_t column) -> Place {
        const auto [found, added] = fields_of_left.try_emplace(column, left_fields.size());
        if (added) {
            left_fields.push_back(left_types[column]);
            left_columns.push_back(column);
        }
        return {false, column, found->second};
    };
    const auto right_place = [&](std::size_t column) -> Place {
        const auto [found, added] = fields_of_right.try_emplace(column, right_fields.size());
        if (added) {
            right_fields.push_back(all_right[column]);
            right_columns.emplace_back(column, found->second);
        }
        return {true, found->second, 0};
    };
    for (const bind::JoinKey& key : keys) {
        bind::for_each_column(key.left, [&](const bind::Expression& column) { left_place(column.index); });
        key_is_column.push_back(key.right.operation == bind::Operation::column);
        if (key_is_column.back()) {
            key_fields.push_back(right_place(key.right.index).index);
        } else {
            key_fields.push_back(right_fields.size());
            right_fields.push_back(key.right.type);
        }
    }

    std::map<std::size_t, std::size_t> positions; // of a column with this number, on both sides together
    std::size_t position_of_next = 0;
    for (const bind::PlanPtr& input : plan.inputs) {
        for (const bind::PlanColumn& column : input->columns)
            positions.try_emplace(column.id, position_of_next++);
    }
    const auto place_of = [&](std::size_t position) {
        return position < left_width ? left_place(position) : right_place(position - left_width);
    };
    // The mark is the last column, and it is no column of an input.
    const std::size_t outputs = plan.columns.size() - (node.kind == JoinKind::mark ? 1 : 0);
    for (std::size_t index = 0; index < outputs; ++index)
        output.push_back(place_of(positions.at(plan.columns[index].id)));

    // If a pair can cause an error, all pairs are looked at. Otherwise the size of
    // a chunk would decide whether the error is seen.
    bool fails = false;
    const auto look = [&](const bind::Expression& expression) {
        fails = fails || opt::can_fail(expression);
        bind::for_each_column(expression, [&](const bind::Expression& column) {
            if (std::ranges::none_of(condition_columns,
                                     [&](const auto& known) { return known.first == column.index; }))
                condition_columns.emplace_back(column.index, place_of(column.index));
        });
    };
    std::ranges::for_each(node.conditions, look);
    if (const auto& member = node.member; member && !member_is_key)
        look(*member);
    stops_early = !gives_pairs && !fails;

    const std::size_t header = right_ordered                 ? right_place_offset + 8
                               : node.kind == JoinKind::full ? used_offset + 8
                                                             : same_offset + 8;
    right_rows = RowLayout(header, right_fields);
    left_rows = RowLayout(ordered ? left_place_offset + 8 : left_place_offset, left_fields);
}

bool HashJoin::orders_right(const bind::Join& node, bool ordered) {
    return exec::gives_pairs(node.kind) ? ordered
                                        : std::ranges::any_of(node.conditions, opt::can_fail) ||
                                              (node.member && opt::can_fail(*node.member));
}

// ---- tables

std::uint64_t HashJoin::table_cost(std::size_t rows) const {
    if (rows == 0)
        return 0;
    return RowDirectory::cost_of(rows) + (right_is_ordered() ? sorting_cost<std::byte*>(rows) : 0);
}

std::uint64_t HashJoin::cost_with(std::uint64_t right_bytes, std::size_t right_rows,
                                  std::uint64_t left_bytes) const {
    const std::uint64_t directory = right_rows == 0 ? 0 : RowDirectory::cost_of(right_rows);
    return right_bytes + std::max(table_cost(right_rows), directory + left_bytes);
}

bool HashJoin::insert(JoinPart& part, std::span<std::byte* const> rows, bool stop) const {
    const RowLayout& layout = shape_.right_rows;
    const auto same = [&](const std::byte* a, const std::byte* b) {
        return std::ranges::all_of(shape_.key_fields, [&](std::size_t index) {
            const RowLayout::Field& field = layout.field(index);
            return dispatch(field.type.physical(), [&]<class T>() {
                return equal<T>(get<T>(a, field.offset), get<T>(b, field.offset));
            });
        });
    };
    for (std::byte* const row : rows)
        part.directory.prefetch_slot(get<std::uint64_t>(row, hash_offset));
    for (std::byte* const row : rows) {
        // A row with a null in its key has no partners. It is only here for a full join.
        if (!std::ranges::all_of(shape_.key_fields, [&](std::size_t index) {
                return get<std::uint8_t>(row, layout.field(index).valid) != 0;
            }))
            continue;
        const auto hash = get<std::uint64_t>(row, hash_offset);
        auto slot = static_cast<std::size_t>(hash);
        std::byte* found = part.directory.walk(hash, slot);
        while (found != nullptr && !(get<std::uint64_t>(found, hash_offset) == hash && same(found, row))) {
            ++slot;
            found = part.directory.walk(hash, slot);
        }
        set<std::byte*>(row, JoinShape::same_offset, found);
        if (found == nullptr) {
            part.directory.put(slot, hash, row);
        } else if (stop) {
            return false;
        } else {
            part.directory.replace(slot, hash, row);
        }
    }
    return true;
}

Result<void> HashJoin::make_table(JoinPart& part, OperatorMemory& memory, const Worker& worker) const {
    std::size_t count = 0;
    for (const Rows& rows : part.rows)
        count += rows.count();
    if (count == 0)
        return {};
    if (!part.directory.reset(count))
        return memory.too_small(RowDirectory::cost_of(count));
    // As long as all keys are different, the order of the rows does not matter.
    bool different = true;
    for (const Rows& rows : part.rows) {
        QUARRY_CHECK(for_each_batch(rows, worker, [&](std::span<std::byte* const> some) -> Result<void> {
            different = different && insert(part, some, right_is_ordered());
            return {};
        }));
    }
    if (different)
        return {};
    // The last row of a key comes in front of the others, so the first one has to be added last.
    Claimed<std::vector<std::byte*>> places(memory);
    if (!places.claim.grow(sorting_cost<std::byte*>(count)))
        return memory.too_small(sorting_cost<std::byte*>(count));
    std::vector<std::byte*>& sorted = places.value;
    sorted.reserve(count);
    for (const Rows& rows : part.rows)
        rows.for_each([&](std::byte* row) { sorted.push_back(row); });
    QUARRY_CHECK(sort_checked(
        sorted, [](const std::byte* a, const std::byte* b) { return right_place(a) > right_place(b); },
        [&] { return worker.check(); }));
    part.directory.clear();
    static constexpr std::size_t batch = 1'024;
    for (std::size_t begin = 0; begin < count; begin += batch) {
        QUARRY_CHECK(worker.check());
        static_cast<void>(insert(
            part, std::span<std::byte* const>(sorted).subspan(begin, std::min(batch, count - begin)), false));
    }
    return {};
}

// ---- right side

class HashJoin::RightSink : public Sink {
  public:
    RightSink(HashJoin& join, const Worker& worker) : join_(join), worker_(worker), writer_(join.right_) {}

    Result<void> push(DataChunk chunk) override {
        const JoinShape& shape = join_.shape_;
        if (chunk.selection.empty())
            return {};
        if (!join_.any_right_.load(std::memory_order_relaxed))
            join_.any_right_.store(true, std::memory_order_relaxed);
        const std::uint64_t first = places_.next(worker_, chunk.selection.count());
        std::vector<Vector> keys;
        keys.reserve(shape.keys.size());
        bool failed = join_.error_morsel_.load(std::memory_order_relaxed) <= worker_.morsel();
        for (std::size_t index = 0; index < shape.keys.size() && !failed; ++index) {
            auto value = evaluate(shape.keys[index].right, chunk, chunk.selection);
            if (value) {
                keys.push_back(std::move(*value));
            } else {
                failed = true;
                keep(std::move(value.error()));
            }
        }
        const bool full = shape.node.kind == JoinKind::full;
        if (failed) {
            // There are no keys any more, but a full join still gives the rows.
            if (!full)
                return {};
            keys.clear();
        }
        SelectionVector rows = chunk.selection;
        std::vector<std::uint64_t> places;
        if (join_.right_is_ordered()) {
            places.resize(rows.count());
            std::iota(places.begin(), places.end(), first);
        }
        if (std::ranges::any_of(keys, &Vector::has_validity)) {
            std::vector<std::uint32_t> valid;
            for (std::size_t index = 0; index < rows.count(); ++index) {
                if (!has_all(keys, rows[index]))
                    continue;
                if (!full && !places.empty())
                    places[valid.size()] = places[index];
                valid.push_back(static_cast<std::uint32_t>(rows[index]));
            }
            if (valid.size() < rows.count()) {
                if (!join_.has_null_.load(std::memory_order_relaxed))
                    join_.has_null_.store(true, std::memory_order_relaxed);
                if (!full)
                    rows = SelectionVector::of(std::move(valid));
            }
        }
        const std::size_t most =
            join_.memory_.is_limited() ? careful_rows : std::max<std::size_t>(rows.count(), 1);
        for (std::size_t begin = 0; begin < rows.count(); begin += most) {
            const std::size_t part = std::min(most, rows.count() - begin);
            QUARRY_CHECK(add(chunk, keys, rows.part(begin, part),
                             places.empty() ? std::span<const std::uint64_t>()
                                            : std::span<const std::uint64_t>(places).subspan(begin, part)));
        }
        return {};
    }
    Result<void> finish() override { return writer_.hand_over_all(); }

  private:
    void keep(Error error) {
        const std::scoped_lock lock(join_.error_mutex_);
        if (worker_.morsel() >= join_.error_morsel_.load(std::memory_order_relaxed))
            return;
        join_.error_ = std::move(error);
        join_.error_morsel_.store(worker_.morsel(), std::memory_order_relaxed);
    }

    Result<void> add(const DataChunk& chunk, const std::vector<Vector>& keys,
                     const SelectionVector& selection, std::span<const std::uint64_t> places) {
        const JoinShape& shape = join_.shape_;
        const RowLayout& layout = shape.right_rows;
        const std::vector<std::uint64_t> hashes = hash_rows(keys, selection);
        std::vector<std::size_t> text_bytes;
        const auto each_column = [&](auto function) {
            for (const auto& [column, field] : shape.right_columns)
                function(chunk.columns[column], layout.field(field));
            for (std::size_t key = 0; key < keys.size(); ++key) {
                if (!shape.key_is_column[key])
                    function(keys[key], layout.field(shape.key_fields[key]));
            }
        };
        if (join_.memory_.is_limited() && !layout.texts().empty()) {
            text_bytes.resize(selection.count());
            each_column([&](const Vector& vector, const RowLayout::Field& /*field*/) {
                add_text_sizes(vector, selection, text_bytes);
            });
        }
        return writer_.add(
            hashes, text_bytes, [&](PartitionWriter& writer, std::size_t begin, std::size_t count) {
                rows_.resize(count);
                for (std::size_t index = 0; index < count; ++index) {
                    rows_[index] = writer.add(hashes[begin + index]);
                    if (!places.empty())
                        set(rows_[index], JoinShape::right_place_offset, places[begin + index]);
                }
                const SelectionVector some = selection.part(begin, count);
                each_column([&](const Vector& vector, const RowLayout::Field& field) {
                    scatter(field, vector, some, rows_, [&](std::size_t index) -> TextArena& {
                        return writer.texts(hashes[begin + index]);
                    });
                });
            });
    }

    HashJoin& join_;
    const Worker& worker_;
    RowPlaces places_;
    SafeWriter writer_;
    std::vector<std::byte*> rows_;
};

class HashJoin::RightStage : public Stage {
  public:
    explicit RightStage(HashJoin& join) : join_(join) {}
    [[nodiscard]] Result<SinkPtr> open(Worker& worker) override {
        return std::make_unique<RightSink>(join_, worker);
    }
    [[nodiscard]] std::optional<std::size_t> step() const override { return join_.step_; }

  private:
    HashJoin& join_;
};

// ---- left side

/// Looks up left rows in tables and gives what comes out of it. For one worker.
class HashJoin::Prober {
  public:
    Prober(const HashJoin& join, const Worker& worker, Sink& next, const Stage& stage)
        : join_(join), shape_(join.shape_), worker_(worker), next_(next), stage_(stage),
          vector_size_(join.execution_.options().vector_size) {}

    [[nodiscard]] bool wants_more() const { return stage_.wants_more(); }

    /// Before the rows of a chunk are looked up.
    void begin(const DataChunk& chunk) { answers_.assign(chunk.size, Answer::no); }
    [[nodiscard]] std::vector<Answer>& answers() { return answers_; }
    /// The places of the selected rows, if the pairs go into a sort.
    void set_places(const DataChunk& chunk, std::span<const std::uint64_t> places) {
        places_.resize(chunk.size);
        for (std::size_t index = 0; index < places.size(); ++index)
            places_[chunk.selection[index]] = static_cast<std::int64_t>(places[index]);
    }

    /// Joins the selected rows with tables, chosen by `bits`. The hash of a row whose key has a null is
    /// not looked at. The right side can come in several pieces: `last` says that no other
    /// one follows, so that rows without a partner are known.
    [[nodiscard]] Result<void> join(const DataChunk& chunk, const std::vector<Vector>& keys,
                                    std::span<const std::uint64_t> hashes,
                                    std::span<const std::unique_ptr<JoinPart>> parts, PartitionBits bits,
                                    bool last) {
        find(chunk, keys, hashes, parts, bits);
        const bool only_key = shape_.node.conditions.empty() && (!shape_.node.member || shape_.member_is_key);
        if (shape_.gives_pairs || !only_key) {
            QUARRY_CHECK(push_pairs(chunk, last));
        } else {
            for (std::size_t index = 0; index < heads_.size(); ++index) {
                if (heads_[index] != nullptr)
                    answers_[chunk.selection[index]] = Answer::yes;
            }
        }
        return shape_.gives_pairs || !last ? Result<void>() : give_answers(chunk);
    }

    /// Gives right rows without a partner.
    [[nodiscard]] Result<void> push_unused(std::span<std::byte* const> rows) {
        for (std::size_t begin = 0; begin < rows.size() && wants_more(); begin += vector_size_) {
            QUARRY_CHECK(worker_.check());
            const auto some = rows.subspan(begin, std::min(vector_size_, rows.size() - begin));
            const std::vector<const std::byte*> part(some.begin(), some.end());
            DataChunk chunk;
            chunk.size = part.size();
            chunk.selection = SelectionVector::all(chunk.size);
            for (std::size_t index = 0; index < shape_.output.size(); ++index) {
                const JoinShape::Place& place = shape_.output[index];
                chunk.columns.push_back(place.right ? gather(shape_.right_rows.field(place.index), part)
                                                    : Vector::null(shape_.output_types[index]));
            }
            if (join_.sort_) {
                chunk.columns.push_back(Vector::constant(Type{TypeId::bigint}, last_place));
                chunk.columns.push_back(right_places(part));
            }
            QUARRY_CHECK(next_.push(std::move(chunk)));
        }
        return {};
    }
    [[nodiscard]] Result<void> push_unused(const std::vector<Rows>& all) {
        for (const Rows& rows : all) {
            QUARRY_CHECK(for_each_batch(rows, worker_, [&](std::span<std::byte* const> some) -> Result<void> {
                std::vector<std::byte*> unused;
                for (std::byte* const row : some) {
                    if (used(row).load(std::memory_order_relaxed) == 0)
                        unused.push_back(row);
                }
                return push_unused(unused);
            }));
        }
        return {};
    }

  private:
    /// Rows that could be partners. Without a right one, the left row has no more pairs, and it is
    /// given with nulls if it had no partner.
    struct Pairs {
        std::vector<std::uint32_t> left;
        std::vector<const std::byte*> right;
    };

    /// Fills `heads_` with the first right row that has the same key, or null.
    void find(const DataChunk& chunk, const std::vector<Vector>& keys, std::span<const std::uint64_t> hashes,
              std::span<const std::unique_ptr<JoinPart>> parts, PartitionBits bits) {
        const SelectionVector& selection = chunk.selection;
        heads_.assign(selection.count(), nullptr);
        if (hashes.empty())
            return;
        const auto directory = [&](std::uint64_t hash) -> const RowDirectory& {
            return parts[bits.of(hash)]->directory;
        };
        slots_.resize(hashes.size());
        open_.clear();
        const bool any_null = std::ranges::any_of(keys, &Vector::has_validity);
        for (std::size_t index = 0; index < hashes.size(); ++index) {
            if ((any_null && !has_all(keys, selection[index])) || directory(hashes[index]).count() == 0)
                continue;
            slots_[index] = static_cast<std::size_t>(hashes[index]);
            open_.push_back(static_cast<std::uint32_t>(index));
            directory(hashes[index]).prefetch_slot(hashes[index]);
        }
        while (!open_.empty()) {
            std::size_t kept = 0;
            for (const std::uint32_t index : open_) {
                heads_[index] = directory(hashes[index]).walk(hashes[index], slots_[index]);
                if (heads_[index] == nullptr)
                    continue;
                prefetch(heads_[index]);
                open_[kept++] = index;
            }
            open_.resize(kept);
            others_.clear();
            for (std::size_t key = 0; key < keys.size(); ++key) {
                keep_same(shape_.right_rows.field(shape_.key_fields[key]), keys[key], selection, heads_,
                          open_, others_);
            }
            for (const std::uint32_t index : others_) {
                ++slots_[index];
                heads_[index] = nullptr;
            }
            open_.swap(others_);
        }
    }

    [[nodiscard]] Result<void> push_pairs(const DataChunk& chunk, bool last) {
        Pairs pairs;
        const std::size_t most = std::min<std::size_t>(vector_size_, heads_.size() * 4);
        pairs.left.reserve(most);
        pairs.right.reserve(most);
        const auto add = [&](std::size_t left, const std::byte* right) -> Result<void> {
            pairs.left.push_back(static_cast<std::uint32_t>(left));
            pairs.right.push_back(right);
            if (pairs.left.size() < vector_size_)
                return {};
            QUARRY_CHECK(worker_.check());
            QUARRY_CHECK(check_pairs(chunk, pairs));
            pairs.left.clear();
            pairs.right.clear();
            return {};
        };
        for (std::size_t index = 0; index < heads_.size() && wants_more(); ++index) {
            const std::size_t left = chunk.selection[index];
            for (const std::byte* right = heads_[index]; right != nullptr; right = next_same(right)) {
                if ((shape_.stops_early && answers_[left] == Answer::yes) || !wants_more())
                    break;
                QUARRY_CHECK(add(left, right));
            }
            if (shape_.keeps_left && last)
                QUARRY_CHECK(add(left, nullptr));
        }
        return pairs.left.empty() || !wants_more() ? Result<void>() : check_pairs(chunk, pairs);
    }

    [[nodiscard]] Vector column_at(const DataChunk& chunk, const Pairs& pairs,
                                   const JoinShape::Place& place) const {
        // The right rows stay until the end of the pipeline, or whoever gets the chunk copies them.
        return place.right ? gather(shape_.right_rows.field(place.index), pairs.right)
                           : chunk.columns[place.index].gather(pairs.left);
    }
    [[nodiscard]] static Vector right_places(std::span<const std::byte* const> rows) {
        Vector places = Vector::create(Type{TypeId::bigint}, rows.size());
        for (std::size_t index = 0; index < rows.size(); ++index) {
            places.mutable_values<std::int64_t>()[index] =
                rows[index] == nullptr ? 0 : static_cast<std::int64_t>(right_place(rows[index]));
        }
        return places;
    }

    [[nodiscard]] Result<void> check_pairs(const DataChunk& chunk, const Pairs& pairs) {
        const bind::Join& node = shape_.node;
        SelectionVector selection = SelectionVector::all(pairs.left.size());
        if (shape_.keeps_left)
            selection = selection.where([&](std::size_t pair) { return pairs.right[pair] != nullptr; });
        std::optional<Vector> member;
        const bool uses_member = node.member && !shape_.member_is_key;
        if (!node.conditions.empty() || uses_member) {
            DataChunk joined;
            joined.size = pairs.left.size();
            joined.selection = SelectionVector::all(joined.size);
            joined.columns.resize(shape_.left_width + shape_.right_width);
            for (const auto& [position, place] : shape_.condition_columns)
                joined.columns[position] = column_at(chunk, pairs, place);
            for (const bind::Expression& condition : node.conditions)
                QUARRY_ASSIGN(selection, select_rows(condition, joined, selection));
            if (uses_member)
                QUARRY_ASSIGN(member, evaluate(*node.member, joined, selection));
        }
        if (!shape_.gives_pairs) {
            selection.for_each([&](std::size_t pair) {
                Answer& answer = answers_[pairs.left[pair]];
                const bool unknown = member && !member->is_valid(pair);
                if (unknown && answer == Answer::no) {
                    answer = Answer::unknown;
                } else if (!unknown && (!member || member->at<std::uint8_t>(pair) != 0)) {
                    answer = Answer::yes;
                }
            });
            return {};
        }

        Pairs kept;
        kept.left.reserve(pairs.left.size());
        kept.right.reserve(pairs.left.size());
        std::size_t next = 0;
        for (std::size_t pair = 0; pair < pairs.left.size(); ++pair) {
            const std::uint32_t left = pairs.left[pair];
            const std::byte* const right = pairs.right[pair];
            const bool partners = next < selection.count() && selection[next] == pair;
            next += partners ? 1 : 0;
            if (partners) {
                if (node.kind == JoinKind::single && answers_[left] == Answer::yes) {
                    return fail(ErrorCode::cardinality,
                                "a subquery that is used as a value gave more than one row",
                                "use an aggregate function, or LIMIT 1", node.where);
                }
                answers_[left] = Answer::yes;
                if (node.kind == JoinKind::full)
                    mark_used(right);
            } else if (right != nullptr || answers_[left] == Answer::yes) {
                continue;
            }
            kept.left.push_back(left);
            kept.right.push_back(right);
        }
        if (kept.left.empty())
            return {};
        DataChunk result;
        result.size = kept.left.size();
        result.selection = SelectionVector::all(result.size);
        result.columns.reserve(shape_.output.size() + 2);
        for (const JoinShape::Place& place : shape_.output)
            result.columns.push_back(column_at(chunk, kept, place));
        if (join_.sort_) {
            Vector places = Vector::create(Type{TypeId::bigint}, result.size);
            for (std::size_t index = 0; index < result.size; ++index)
                places.mutable_values<std::int64_t>()[index] = places_[kept.left[index]];
            result.columns.push_back(std::move(places));
            result.columns.push_back(right_places(kept.right));
        }
        return next_.push(std::move(result));
    }

    static void mark_used(const std::byte* row) {
        // Several workers can find the same row. Most of the time somebody else was here before.
        const std::atomic_ref<std::uint8_t> flag =
            used(const_cast<std::byte*>(row)); // NOLINT(cppcoreguidelines-pro-type-const-cast)
        if (flag.load(std::memory_order_relaxed) == 0)
            flag.store(1, std::memory_order_relaxed);
    }

    [[nodiscard]] Result<void> give_answers(DataChunk chunk) {
        const JoinKind kind = shape_.node.kind;
        if (shape_.member_is_key && join_.has_null_.load(std::memory_order_relaxed)) {
            for (Answer& answer : answers_)
                answer = answer == Answer::no ? Answer::unknown : answer;
        }
        if (kind != JoinKind::mark) {
            const Answer wanted = kind == JoinKind::semi ? Answer::yes : Answer::no;
            chunk.selection = chunk.selection.where([&](std::size_t row) { return answers_[row] == wanted; });
            if (chunk.selection.empty())
                return {};
        }
        std::vector<Vector> columns;
        columns.reserve(shape_.output.size() + 3);
        for (const JoinShape::Place& place : shape_.output)
            columns.push_back(chunk.columns[place.index]);
        if (kind == JoinKind::mark) {
            Vector mark = Vector::create(Type{TypeId::boolean}, chunk.size);
            auto* const values = mark.mutable_values<std::uint8_t>();
            auto* const validity = shape_.node.member ? mark.mutable_validity() : nullptr;
            for (std::size_t row = 0; row < chunk.size; ++row) {
                values[row] = truth(answers_[row] == Answer::yes);
                if (validity != nullptr)
                    validity[row] = truth(answers_[row] != Answer::unknown);
            }
            columns.push_back(std::move(mark));
        }
        if (join_.sort_) {
            Vector places = Vector::create(Type{TypeId::bigint}, chunk.size);
            std::ranges::copy(places_, places.mutable_values<std::int64_t>());
            columns.push_back(std::move(places));
            columns.push_back(Vector::constant(Type{TypeId::bigint}, std::int64_t{0}));
        }
        chunk.columns = std::move(columns);
        return next_.push(std::move(chunk));
    }

    const HashJoin& join_;
    const JoinShape& shape_;
    const Worker& worker_;
    Sink& next_;
    const Stage& stage_;
    std::size_t vector_size_;
    std::vector<Answer> answers_;      // for the rows of the chunk
    std::vector<std::int64_t> places_; // of the rows of the chunk, if there is a sort
    std::vector<const std::byte*> heads_;
    std::vector<std::size_t> slots_;
    std::vector<std::uint32_t> open_;
    std::vector<std::uint32_t> others_;
};

namespace {

Result<std::vector<Vector>> left_keys(const JoinShape& shape, const DataChunk& chunk) {
    std::vector<Vector> keys;
    keys.reserve(shape.keys.size());
    for (const bind::JoinKey& key : shape.keys) {
        QUARRY_TRY(value, evaluate(key.left, chunk, chunk.selection));
        keys.push_back(std::move(value));
    }
    return keys;
}

} // namespace

class HashJoin::LeftSink : public Sink {
  public:
    LeftSink(HashJoin& join, const Worker& worker, SinkPtr next)
        : join_(join), worker_(worker), next_(std::move(next)), prober_(join, worker, *next_, join.target()) {
        if (join.left_)
            writer_.emplace(*join.left_);
    }

    Result<void> push(DataChunk chunk) override {
        if (chunk.selection.empty())
            return {};
        const JoinShape& shape = join_.shape_;
        std::vector<std::uint64_t> places;
        if (join_.sort_) {
            places.resize(chunk.selection.count());
            std::iota(places.begin(), places.end(), places_.next(worker_, places.size()));
        }
        std::vector<Vector> keys;
        std::vector<std::uint64_t> hashes;
        const bool any_right = join_.any_right_.load(std::memory_order_relaxed);
        if (any_right) {
            if (join_.error_)
                return std::unexpected(*join_.error_);
            QUARRY_ASSIGN(keys, left_keys(shape, chunk));
            hashes = hash_rows(keys, chunk.selection);
            if (writer_)
                QUARRY_CHECK(put_away(*writer_, chunk, keys, hashes, places));
        }
        prober_.begin(chunk);
        if (shape.member_is_key && any_right && keys[0].has_validity()) {
            chunk.selection.for_each([&](std::size_t row) {
                if (!keys[0].is_valid(row))
                    prober_.answers()[row] = Answer::unknown;
            });
        }
        if (join_.sort_)
            prober_.set_places(chunk, places);
        return prober_.join(chunk, keys, hashes, join_.parts_, join_.right_.bits(), true);
    }
    Result<void> end_morsel() override { return next_->end_morsel(); }
    Result<void> finish() override {
        if (writer_)
            QUARRY_CHECK(writer_->hand_over_all());
        return next_->finish();
    }

  private:
    /// Writes the rows whose partners are in the file to another one.
    Result<void> put_away(SafeWriter& writer, DataChunk& chunk, const std::vector<Vector>& keys,
                          std::vector<std::uint64_t>& hashes, std::vector<std::uint64_t>& places) {
        std::vector<std::uint32_t> here;
        std::vector<std::uint32_t> away;
        std::vector<std::uint64_t> away_hashes;
        std::vector<std::uint64_t> away_places;
        const bool any_null = std::ranges::any_of(keys, &Vector::has_validity);
        for (std::size_t index = 0; index < hashes.size(); ++index) {
            const std::size_t row = chunk.selection[index];
            const bool stays = join_.parts_[join_.right_.bits().of(hashes[index])] != nullptr ||
                               (any_null && !has_all(keys, row));
            if (stays) {
                hashes[here.size()] = hashes[index];
                if (!places.empty())
                    places[here.size()] = places[index];
                here.push_back(static_cast<std::uint32_t>(row));
            } else {
                away.push_back(static_cast<std::uint32_t>(row));
                away_hashes.push_back(hashes[index]);
                if (!places.empty())
                    away_places.push_back(places[index]);
            }
        }
        if (away.empty())
            return {};
        hashes.resize(here.size());
        places.resize(places.empty() ? 0 : here.size());
        chunk.selection = SelectionVector::of(std::move(here));
        const SelectionVector rows = SelectionVector::of(std::move(away));
        for (std::size_t begin = 0; begin < rows.count(); begin += careful_rows) {
            const std::size_t part = std::min(careful_rows, rows.count() - begin);
            QUARRY_CHECK(worker_.check());
            QUARRY_CHECK(write(writer, chunk, rows.part(begin, part),
                               std::span<const std::uint64_t>(away_hashes).subspan(begin, part),
                               away_places.empty()
                                   ? std::span<const std::uint64_t>()
                                   : std::span<const std::uint64_t>(away_places).subspan(begin, part)));
        }
        return {};
    }

    Result<void> write(SafeWriter& to, const DataChunk& chunk, const SelectionVector& selection,
                       std::span<const std::uint64_t> hashes, std::span<const std::uint64_t> places) {
        const JoinShape& shape = join_.shape_;
        const RowLayout& layout = shape.left_rows;
        std::vector<std::size_t> text_bytes(layout.texts().empty() ? 0 : selection.count());
        for (std::size_t field = 0; field < shape.left_columns.size() && !text_bytes.empty(); ++field)
            add_text_sizes(chunk.columns[shape.left_columns[field]], selection, text_bytes);
        return to.add(hashes, text_bytes, [&](PartitionWriter& writer, std::size_t begin, std::size_t count) {
            std::vector<std::byte*> rows(count);
            for (std::size_t index = 0; index < count; ++index) {
                rows[index] = writer.add(hashes[begin + index]);
                if (!places.empty())
                    set(rows[index], JoinShape::left_place_offset, places[begin + index]);
            }
            const SelectionVector some = selection.part(begin, count);
            for (std::size_t field = 0; field < shape.left_columns.size(); ++field) {
                scatter(layout.field(field), chunk.columns[shape.left_columns[field]], some, rows,
                        [&](std::size_t index) -> TextArena& { return writer.texts(hashes[begin + index]); });
            }
        });
    }

    HashJoin& join_;
    const Worker& worker_;
    SinkPtr next_;
    Prober prober_;
    RowPlaces places_;
    std::optional<SafeWriter> writer_;
};

class HashJoin::LeftStage : public PassingStage {
  public:
    LeftStage(HashJoin& join, Stage& next) : PassingStage(next), join_(join) {}
    [[nodiscard]] Result<SinkPtr> open(Worker& worker) override {
        QUARRY_TRY(sink, next().open(worker));
        return std::make_unique<LeftSink>(join_, worker, std::move(sink));
    }
    [[nodiscard]] std::optional<std::size_t> step() const override { return join_.step_; }

  private:
    HashJoin& join_;
};

// ---- rows without a partner

/// The right rows without a partner, for a full join.
class HashJoin::UnusedSource : public Source {
  public:
    explicit UnusedSource(const HashJoin& join) : join_(join) {}

    /// In the order in which they came, if nobody sorts them later.
    [[nodiscard]] Result<void> sort(const Worker& worker) {
        for (const std::unique_ptr<JoinPart>& part : join_.parts_) {
            for (const Rows& rows : part->rows) {
                QUARRY_CHECK(
                    for_each_batch(rows, worker, [&](std::span<std::byte* const> some) -> Result<void> {
                        std::ranges::copy_if(some, std::back_inserter(sorted_), [](std::byte* row) {
                            return used(row).load(std::memory_order_relaxed) == 0;
                        });
                        return {};
                    }));
            }
        }
        is_sorted_ = true;
        return sort_checked(
            sorted_, [](const std::byte* a, const std::byte* b) { return right_place(a) < right_place(b); },
            [&] { return worker.check(); });
    }

    [[nodiscard]] std::uint64_t morsels() const override {
        return is_sorted_ ? (sorted_.size() + rows_of_morsel - 1) / rows_of_morsel : join_.parts_.size();
    }
    [[nodiscard]] Result<std::unique_ptr<MorselWork>> open(Worker& worker, Sink& next,
                                                           const Stage& stage) override {
        return std::make_unique<Work>(*this, worker, next, stage);
    }

  private:
    static constexpr std::size_t rows_of_morsel = 65'536;

    class Work : public MorselWork {
      public:
        Work(const UnusedSource& source, const Worker& worker, Sink& next, const Stage& stage)
            : source_(source), prober_(source.join_, worker, next, stage) {}
        Result<void> run(std::uint64_t morsel) override {
            const auto index = static_cast<std::size_t>(morsel);
            if (!source_.is_sorted_) {
                const auto& part = source_.join_.parts_[index];
                return part == nullptr ? Result<void>() : prober_.push_unused(part->rows);
            }
            const std::span<std::byte* const> rows = source_.sorted_;
            const std::size_t first = index * rows_of_morsel;
            return prober_.push_unused(rows.subspan(first, std::min(rows_of_morsel, rows.size() - first)));
        }

      private:
        const UnusedSource& source_;
        Prober prober_;
    };

    const HashJoin& join_;
    std::vector<std::byte*> sorted_;
    bool is_sorted_ = false;
};

// ---- partitions in files

/// Joins each partition of the right side that is in a file with the left rows that belong to it.
class HashJoin::SpilledSource : public Source {
  public:
    explicit SpilledSource(HashJoin& join) : join_(join) {}

    [[nodiscard]] Result<void> prepare() {
        HashJoin& join = join_;
        std::uint64_t rows = 0;
        std::uint64_t largest = 0;
        for (std::size_t index = 0; index < join.parts_.size(); ++index) {
            if (join.parts_[index] != nullptr)
                continue;
            partitions_.push_back(index);
            const Partition& right = join.right_.all()[index];
            const Partition& left = join.left_->all()[index];
            rows += right.count() + left.count();
            largest = std::max(
                largest, join.cost_with(right.spilled_cost(), right.count(), left.largest_spilled()));
        }
        QUARRY_CHECK(join.execution_.make_room(join.memory_, largest));
        spaces_ = Workspace::for_workers(join.memory_, largest, join.execution_.workers_for(rows));
        return {};
    }

    [[nodiscard]] std::uint64_t morsels() const override { return partitions_.size(); }
    [[nodiscard]] std::size_t most_workers() const override { return spaces_.size(); }
    [[nodiscard]] Result<std::unique_ptr<MorselWork>> open(Worker& worker, Sink& next,
                                                           const Stage& stage) override;

  private:
    using Partition = Partitions::Partition;

    class Work;

    HashJoin& join_;
    std::vector<std::size_t> partitions_;
    std::vector<std::unique_ptr<Workspace>> spaces_; // by the number of the worker
};

class HashJoin::SpilledSource::Work : public MorselWork {
  public:
    Work(const SpilledSource& source, const Worker& worker, Sink& next, const Stage& stage)
        : join_(source.join_), source_(source), worker_(worker), prober_(join_, worker, next, stage),
          space_(*source.spaces_[worker.number()]) {}

    Result<void> run(std::uint64_t morsel) override {
        const std::size_t index = source_.partitions_[static_cast<std::size_t>(morsel)];
        return join(join_.right_.all()[index], join_.left_->all()[index], join_.right_.bits(), true);
    }

  private:
    // NOLINTNEXTLINE(misc-no-recursion)
    Result<void> join(const Partition& right, const Partition& left, PartitionBits bits, bool may_split) {
        const JoinKind kind = join_.shape_.node.kind;
        if (left.empty() && (right.empty() || kind != JoinKind::full))
            return {};
        if (right.empty() && (kind == JoinKind::inner || kind == JoinKind::semi))
            return {};
        QUARRY_CHECK(worker_.check());
        const std::uint64_t needed =
            join_.cost_with(right.spilled_cost(), right.count(), left.largest_spilled());
        const bool can_split =
            may_split && !join_.shape_.keys.empty() && bits.used + bits.count + bits_of_split <= most_bits;
        if (needed <= space_.memory().available() || !can_split)
            return join_pieces(right, left);
        return split(right, left, bits.next(bits_of_split));
    }

    /// Splits both sides by more bits of the hash.
    // NOLINTNEXTLINE(misc-no-recursion)
    Result<void> split(const Partition& right, const Partition& left, PartitionBits bits) {
        Partitions right_parts(join_.execution_, space_.memory(), join_.shape_.right_rows, bits, 1);
        Partitions left_parts(join_.execution_, space_.memory(), join_.shape_.left_rows, bits, 1);
        QUARRY_CHECK(move(right, right_parts));
        QUARRY_CHECK(move(left, left_parts));
        for (std::size_t index = 0; index < bits.partitions(); ++index) {
            const Partition& part = right_parts.all()[index];
            // If nearly all rows have stayed together, many of them have the same key. Then more
            // bits do not help.
            const bool helps = part.count() < right.count() - right.count() / 8;
            QUARRY_CHECK(join(part, left_parts.all()[index], bits, helps));
        }
        join_.spilled_later_ += right_parts.spilled_bytes() + left_parts.spilled_bytes();
        join_.partitions_later_ += bits.partitions();
        return {};
    }

    Result<void> move(const Partition& from, Partitions& to) {
        for (std::size_t index = 0; index < to.bits().partitions(); ++index)
            to.keep_on_disk(index);
        SafeWriter writer(to);
        const RowLayout& layout = to.layout();
        for (const Rows::Spilled& part : from.spilled) {
            Rows rows(layout, space_.memory());
            if (!rows.reserve_for(part)) {
                QUARRY_CHECK(writer.hand_over_all());
                if (!rows.reserve_for(part))
                    return space_.memory().too_small(Rows::cost_of(part));
            }
            QUARRY_CHECK(rows.read(part));
            QUARRY_CHECK(for_each_batch(rows, worker_, [&](std::span<std::byte* const> some) -> Result<void> {
                for (std::size_t begin = 0; begin < some.size(); begin += careful_rows)
                    QUARRY_CHECK(copy(some.subspan(begin, std::min(careful_rows, some.size() - begin)),
                                      layout, writer));
                return {};
            }));
        }
        return writer.hand_over_all();
    }
    static Result<void> copy(std::span<std::byte* const> rows, const RowLayout& layout, SafeWriter& to) {
        std::vector<std::uint64_t> hashes(rows.size());
        std::vector<std::size_t> text_bytes(layout.texts().empty() ? 0 : rows.size());
        for (std::size_t index = 0; index < rows.size(); ++index) {
            hashes[index] = get<std::uint64_t>(rows[index], hash_offset);
            if (!text_bytes.empty())
                text_bytes[index] = layout.text_bytes(rows[index]);
        }
        return to.add(hashes, text_bytes, [&](PartitionWriter& writer, std::size_t begin, std::size_t count) {
            for (const std::byte* const row : rows.subspan(begin, count))
                writer.add_copy(row);
        });
    }

    /// As many right rows as have room, joined with all left rows, then the next ones. For all
    /// but an inner join it has to be kept which left rows have a partner.
    Result<void> join_pieces(const Partition& right, const Partition& left) {
        const std::uint64_t needed =
            join_.cost_with(right.spilled_cost(), right.count(), left.largest_spilled());
        const bool several = needed > space_.memory().available();
        std::vector<Answer> answers;
        MemoryClaim claim(space_.memory());
        if (several) {
            if (!claim.grow(left.count()))
                return space_.memory().too_small(left.count());
            answers.resize(left.count(), Answer::no);
        }
        std::size_t next = 0;
        do {
            QUARRY_CHECK(worker_.check());
            const std::uint64_t free = space_.memory().available();
            std::vector<std::unique_ptr<JoinPart>> parts;
            JoinPart& part = *parts.emplace_back(std::make_unique<JoinPart>(space_.memory()));
            const std::uint64_t most_left = left.largest_spilled();
            std::uint64_t bytes = 0;
            std::size_t rows = 0;
            for (; next < right.spilled.size(); ++next) {
                const Rows::Spilled& spilled = right.spilled[next];
                const std::uint64_t more = bytes + Rows::cost_of(spilled);
                // The first one is tried in any case, so that the error says what is missing.
                if (rows > 0 && join_.cost_with(more, rows + spilled.count, most_left) > free)
                    break;
                Rows& read = part.rows.emplace_back(join_.shape_.right_rows, space_.memory());
                if (!read.reserve_for(spilled))
                    return space_.memory().too_small(join_.cost_with(more, spilled.count, most_left));
                QUARRY_CHECK(read.read(spilled));
                QUARRY_CHECK(worker_.check());
                bytes = more;
                rows += spilled.count;
            }
            Result<void> made = join_.make_table(part, space_.memory(), worker_);
            if (made ? most_left > space_.memory().available()
                     : made.error().code == ErrorCode::memory) {
                // The error counts all that is needed at once, and not only what came last.
                parts.clear();
                return space_.memory().too_small(join_.cost_with(bytes, rows, most_left));
            }
            QUARRY_CHECK(std::move(made));
            QUARRY_CHECK(probe(left, parts, answers, next == right.spilled.size()));
            if (join_.shape_.node.kind == JoinKind::full)
                QUARRY_CHECK(prober_.push_unused(part.rows));
        } while (next < right.spilled.size() && prober_.wants_more());
        return {};
    }

    Result<void> probe(const Partition& left, std::span<const std::unique_ptr<JoinPart>> parts,
                       std::vector<Answer>& answers, bool last) {
        const JoinShape& shape = join_.shape_;
        const std::size_t vector_size = join_.execution_.options().vector_size;
        std::size_t done = 0;
        for (const Rows::Spilled& spilled : left.spilled) {
            Rows rows(shape.left_rows, space_.memory());
            if (!rows.reserve_for(spilled))
                return space_.memory().too_small(Rows::cost_of(spilled));
            QUARRY_CHECK(rows.read(spilled));
            // A chunk at a time: no budget knows of a list of all rows.
            const auto probe_some = [&](std::span<const std::byte* const> some) -> Result<void> {
                if (!prober_.wants_more())
                    return {};
                DataChunk chunk;
                chunk.size = some.size();
                chunk.selection = SelectionVector::all(chunk.size);
                chunk.columns.resize(shape.left_width);
                for (std::size_t field = 0; field < shape.left_columns.size(); ++field)
                    chunk.columns[shape.left_columns[field]] = gather(shape.left_rows.field(field), some);
                std::vector<std::uint64_t> hashes(some.size());
                std::vector<std::uint64_t> places(join_.sort_ ? some.size() : 0);
                for (std::size_t index = 0; index < some.size(); ++index) {
                    hashes[index] = get<std::uint64_t>(some[index], hash_offset);
                    if (!places.empty())
                        places[index] = get<std::uint64_t>(some[index], JoinShape::left_place_offset);
                }
                QUARRY_TRY_CONST(keys, left_keys(shape, chunk));
                prober_.begin(chunk);
                if (join_.sort_)
                    prober_.set_places(chunk, places);
                const std::span<Answer> known =
                    answers.empty() ? std::span<Answer>() : std::span(answers).subspan(done, some.size());
                std::ranges::copy(known, prober_.answers().begin());
                QUARRY_CHECK(prober_.join(chunk, keys, hashes, parts, {}, last));
                if (!known.empty())
                    std::ranges::copy(prober_.answers(), known.begin());
                done += some.size();
                return {};
            };
            QUARRY_CHECK(for_each_batch(rows, worker_, probe_some, vector_size));
            if (!prober_.wants_more())
                return {};
        }
        return {};
    }

    HashJoin& join_;
    const SpilledSource& source_;
    const Worker& worker_;
    Prober prober_;
    Workspace& space_;
};

Result<std::unique_ptr<MorselWork>> HashJoin::SpilledSource::open(Worker& worker, Sink& next,
                                                                  const Stage& stage) {
    return std::make_unique<Work>(*this, worker, next, stage);
}

// ---- join

HashJoin::HashJoin(Execution& execution, const bind::Plan& plan, std::optional<std::size_t> step,
                   bool ordered)
    : execution_(execution), step_(step), shape_(plan, ordered), memory_(execution.budget(), "JOIN"),
      right_(execution, memory_, shape_.right_rows,
             {0, shape_.keys.empty() ? 0 : PartitionBits::usual(memory_)}, execution.threads()),
      collecting_(execution, right_), right_stage_(std::make_unique<RightStage>(*this)),
      unused_claim_(memory_) {}

HashJoin::~HashJoin() {
    execution_.free_parts(memory_.used(), parts_.size(), [this](std::size_t part) { parts_[part].reset(); });
}

Stage& HashJoin::right() { return *right_stage_; }

/// Moves partitions to the file until the tables for the others have room.
Result<void> HashJoin::make_room() {
    if (!memory_.is_limited())
        return {};
    collecting_.end();
    std::vector<Partitions::Partition>& all = right_.all();
    while (true) {
        std::uint64_t needed = 0;
        std::size_t rows = 0;
        bool any_spilled = false;
        for (const Partitions::Partition& partition : all) {
            any_spilled = any_spilled || partition.on_disk;
            if (partition.on_disk)
                continue;
            needed += table_cost(partition.count()) + partition.spilled_cost();
            rows += partition.count();
        }
        // The left rows that go to a file need blocks to be collected in.
        if (any_spilled)
            needed += memory_.promise() / 2;
        const bool sorts_unused = shape_.node.kind == JoinKind::full && shape_.ordered;
        if (sorts_unused)
            needed += sorting_cost<std::byte*>(rows);
        if (needed <= memory_.available()) {
            if (sorts_unused && !unused_claim_.grow(sorting_cost<std::byte*>(rows)))
                return memory_.too_small(needed);
            break;
        }
        QUARRY_TRY_CONST(more, right_.spill_one());
        if (more)
            continue;
        // Some have only rows that had no room when they came.
        const auto partly = std::ranges::find_if(all, [](const Partitions::Partition& partition) {
            return !partition.on_disk && !partition.spilled.empty();
        });
        if (partly == all.end())
            return memory_.too_small(needed);
        right_.keep_on_disk(static_cast<std::size_t>(partly - all.begin()));
    }
    for (std::size_t index = 0; index < all.size(); ++index) {
        if (!all[index].on_disk && !all[index].spilled.empty())
            QUARRY_CHECK(right_.read_back(index));
    }
    return {};
}

Result<Stage*> HashJoin::left(Stage& next) {
    next_ = &next;
    QUARRY_CHECK(make_room());
    std::uint64_t rows = 0;
    std::vector<Partitions::Partition>& all = right_.all();
    parts_.resize(all.size());
    for (std::size_t index = 0; index < all.size(); ++index) {
        if (all[index].on_disk) {
            spilled_ = true;
            continue;
        }
        rows += all[index].count();
        parts_[index] = std::make_unique<JoinPart>(memory_);
        parts_[index]->rows = std::exchange(all[index].rows, {});
    }
    QUARRY_CHECK(execution_.run_tasks(
        step_, parts_.size(), execution_.workers_for(rows), [this](Worker& worker, std::uint64_t part) {
            JoinPart* const own = parts_[static_cast<std::size_t>(part)].get();
            return own == nullptr ? Result<void>() : make_table(*own, memory_, worker);
        }));
    if (spilled_) {
        // Half of what is left, because larger parts of partitions are less work.
        left_space_.emplace(memory_, std::max(memory_.promise(), memory_.available()) / 2);
        left_ = std::make_unique<Partitions>(execution_, left_space_->memory(), shape_.left_rows,
                                             right_.bits(), execution_.threads());
        for (std::size_t index = 0; index < parts_.size(); ++index) {
            if (parts_[index] == nullptr)
                left_->keep_on_disk(index);
        }
        if (shape_.ordered) {
            // The pairs of partitions in files come after all others. A sort brings them back.
            std::vector<Type> types = shape_.output_types;
            types.insert(types.end(), 2, Type{TypeId::bigint});
            const std::size_t width = shape_.output_types.size();
            sort_ =
                std::make_unique<SortStage>(execution_, "JOIN", std::vector<SortColumn>{{width}, {width + 1}},
                                            types, std::nullopt, step_, 2, &memory_);
        }
    }
    left_stage_ = std::make_unique<LeftStage>(*this, target());
    return left_stage_.get();
}

Result<void> HashJoin::finish() {
    if (shape_.node.kind == JoinKind::full) {
        UnusedSource source(*this);
        if (shape_.ordered && !sort_) {
            QUARRY_CHECK(execution_.run_tasks(
                step_, 1, 1, [&](Worker& worker, std::uint64_t /*task*/) { return source.sort(worker); }));
        }
        QUARRY_CHECK(execution_.run(source, target()));
    }
    if (left_space_) {
        // Nothing of the rows in memory is needed any more.
        for (std::unique_ptr<JoinPart>& part : parts_) {
            if (part != nullptr) {
                part->rows.clear();
                part->directory = RowDirectory(memory_);
            }
        }
        unused_claim_.clear();
        left_space_->release();
        SpilledSource source(*this);
        QUARRY_CHECK(source.prepare());
        QUARRY_CHECK(execution_.run(source, target()));
    }
    if (execution_.tracer() != nullptr && step_) {
        execution_.tracer()->add(
            *step_,
            {.peak = memory_.peak(),
             .spilled = right_.spilled_bytes() + (left_ ? left_->spilled_bytes() : 0) + spilled_later_.load(),
             .partitions = right_.bits().partitions() + partitions_later_.load(),
             .spilled_partitions = right_.spilled_partitions()});
    }
    return sort_ ? sort_->finish(*next_) : Result<void>();
}

} // namespace quarry::exec

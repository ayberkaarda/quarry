#include "engine/exec/join.hpp"

#include "engine/exec/evaluate.hpp"
#include "engine/exec/kernels.hpp"
#include "engine/opt/failure.hpp"

#include <algorithm>
#include <utility>

namespace quarry::exec {

namespace {

using bind::JoinKind;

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

std::vector<Type> types_of(const std::vector<bind::JoinKey>& keys) {
    std::vector<Type> types;
    types.reserve(keys.size());
    for (const bind::JoinKey& key : keys)
        types.push_back(key.right.type);
    return types;
}

/// The selected rows in which no key is null.
SelectionVector without_nulls(const std::vector<Vector>& keys, const SelectionVector& selection) {
    if (std::ranges::none_of(keys, &Vector::has_validity))
        return selection;
    return selection.where([&](std::size_t row) {
        return std::ranges::all_of(keys, [&](const Vector& key) { return key.is_valid(row); });
    });
}

std::vector<bind::JoinKey> keys_of(const bind::Plan& plan) {
    if (auto key = key_of_member(plan))
        return {std::move(*key)};
    return std::get<bind::Join>(plan.node).keys;
}

} // namespace

// ---- build

JoinTable::JoinTable(const bind::Plan& plan)
    : keys_(keys_of(plan)), member_is_key_(key_of_member(plan).has_value()), table_(types_of(keys_)) {
    for (const bind::PlanColumn& column : plan.inputs[1]->columns)
        columns_.push_back(std::make_shared<Column>(column.type));
}

Result<bool> JoinTable::push(DataChunk chunk) {
    const SelectionVector& selection = chunk.selection;
    if (selection.empty())
        return true;
    QUARRY_CHECK(check_rows(rows_ + selection.count()));
    rows_ += selection.count();
    if (error_)
        return true; // only whether there are rows still matters
    for (std::size_t index = 0; index < columns_.size(); ++index)
        columns_[index]->append(chunk.columns[index], selection);
    if (keys_.empty()) {
        numbers_.resize(rows_, 0);
        return true;
    }
    std::vector<Vector> keys;
    keys.reserve(keys_.size());
    for (const bind::JoinKey& key : keys_) {
        auto value = evaluate(key.right, chunk, selection);
        if (!value) {
            error_ = std::move(value.error());
            return true;
        }
        keys.push_back(std::move(*value));
    }
    const SelectionVector valid = without_nulls(keys, selection);
    has_null_ = has_null_ || valid.count() < selection.count();
    std::vector<std::uint32_t> numbers;
    table_.find_or_add(keys, valid, numbers);
    if (valid.count() == selection.count()) {
        numbers_.insert(numbers_.end(), numbers.begin(), numbers.end());
        return true;
    }
    std::size_t next = 0;
    selection.for_each([&](std::size_t row) {
        const bool is_next = next < valid.count() && valid[next] == row;
        numbers_.push_back(is_next ? numbers[next] : no_row);
        next += is_next ? 1 : 0;
    });
    return true;
}

void JoinTable::finish() {
    if (error_)
        return;
    const std::size_t keys = keys_.empty() ? 1 : table_.size();
    // begins_[n + 1] counts the rows of key n, then it is where they begin, and
    // after they are placed it is where they end.
    begins_.assign(keys + 2, 0);
    for (const std::uint32_t number : numbers_) {
        if (number != no_row)
            ++begins_[number + 2];
    }
    for (std::size_t number = 2; number < begins_.size(); ++number)
        begins_[number] += begins_[number - 1];
    ordered_.resize(begins_.back());
    for (std::size_t row = 0; row < numbers_.size(); ++row) {
        if (numbers_[row] != no_row)
            ordered_[begins_[numbers_[row] + 1]++] = static_cast<std::uint32_t>(row);
    }
    numbers_ = {};
}

Result<void> JoinTable::find(const DataChunk& chunk, std::vector<std::uint32_t>& numbers) const {
    const SelectionVector& selection = chunk.selection;
    numbers.assign(selection.count(), no_row);
    if (rows_ == 0)
        return {};
    if (error_)
        return std::unexpected(*error_);
    if (keys_.empty()) {
        std::ranges::fill(numbers, 0U);
        return {};
    }
    std::vector<Vector> keys;
    keys.reserve(keys_.size());
    for (const bind::JoinKey& key : keys_) {
        QUARRY_TRY(value, evaluate(key.left, chunk, selection));
        keys.push_back(std::move(value));
    }
    // A key with a null is not in the table, so it is not found either.
    table_.find(keys, selection, numbers);
    if (member_is_key_) {
        for (std::size_t index = 0; index < numbers.size(); ++index) {
            if (!keys[0].is_valid(selection[index]))
                numbers[index] = null_key;
        }
    }
    return {};
}

// ---- probe

JoinProbe::JoinProbe(const bind::Plan& plan, const JoinTable& table, const ExecuteOptions& options,
                     Sink& next)
    : node_(std::get<bind::Join>(plan.node)), table_(table), options_(options), next_(next),
      gives_pairs_(node_.kind == JoinKind::inner || node_.kind == JoinKind::left ||
                   node_.kind == JoinKind::full || node_.kind == JoinKind::single),
      keeps_left_(gives_pairs_ && node_.kind != JoinKind::inner) {
    std::vector<std::size_t> ids;
    for (const bind::PlanColumn& column : plan.inputs[0]->columns) {
        ids.push_back(column.id);
        left_types_.push_back(column.type);
    }
    if (gives_pairs_) {
        for (const bind::PlanColumn& column : plan.inputs[1]->columns)
            ids.push_back(column.id);
    }
    // The mark is the last column, and it is no column of an input.
    const std::size_t outputs = plan.columns.size() - (node_.kind == JoinKind::mark ? 1 : 0);
    for (std::size_t index = 0; index < outputs; ++index) {
        const auto found = std::ranges::find(ids, plan.columns[index].id);
        output_.push_back(static_cast<std::size_t>(found - ids.begin()));
    }
    // If a pair can cause an error, all pairs are looked at. Otherwise the size of
    // a chunk would decide whether the error is seen.
    bool fails = false;
    const auto look = [&](const bind::Expression& expression) {
        fails = fails || opt::can_fail(expression);
        bind::for_each_column(expression, [&](const bind::Expression& column) {
            if (!std::ranges::contains(condition_columns_, column.index))
                condition_columns_.push_back(column.index);
        });
    };
    std::ranges::for_each(node_.conditions, look);
    if (const auto& member = node_.member)
        look(*member);
    stops_early_ = !gives_pairs_ && !fails;
    if (node_.kind == JoinKind::full)
        used_.resize(table.rows());
}

Result<bool> JoinProbe::push(DataChunk chunk) {
    if (chunk.selection.empty())
        return true;
    std::vector<std::uint32_t> numbers;
    QUARRY_CHECK(table_.find(chunk, numbers));
    answers_.assign(chunk.size, Answer::no);
    const bool only_key = node_.conditions.empty() && (!node_.member || table_.member_is_key());
    if (!gives_pairs_ && only_key) {
        answer_by_key(chunk, numbers);
        return give_answers(std::move(chunk));
    }
    QUARRY_TRY_CONST(more, push_pairs(chunk, numbers));
    if (gives_pairs_)
        return more;
    return give_answers(std::move(chunk));
}

void JoinProbe::answer_by_key(const DataChunk& chunk, const std::vector<std::uint32_t>& numbers) {
    for (std::size_t index = 0; index < numbers.size(); ++index) {
        Answer& answer = answers_[chunk.selection[index]];
        const bool missing = numbers[index] == no_row;
        if (numbers[index] == null_key || (missing && table_.member_is_key() && table_.has_null_member())) {
            answer = Answer::unknown;
        } else if (!missing) {
            answer = Answer::yes;
        }
    }
}

Result<bool> JoinProbe::push_pairs(const DataChunk& chunk, const std::vector<std::uint32_t>& numbers) {
    Pairs pairs;
    const auto add = [&](std::size_t left, std::uint32_t right) -> Result<bool> {
        pairs.left.push_back(static_cast<std::uint32_t>(left));
        pairs.right.push_back(right);
        if (pairs.left.size() < options_.vector_size)
            return true;
        QUARRY_TRY_CONST(more, check_pairs(chunk, pairs));
        pairs.left.clear();
        pairs.right.clear();
        return more;
    };
    for (std::size_t index = 0; index < numbers.size(); ++index) {
        const std::size_t left = chunk.selection[index];
        if (numbers[index] != no_row) {
            for (const std::uint32_t right : table_.rows_of(numbers[index])) {
                if (stops_early_ && answers_[left] == Answer::yes)
                    break;
                QUARRY_TRY_CONST(more, add(left, right));
                if (!more)
                    return false;
            }
        }
        if (keeps_left_) {
            QUARRY_TRY_CONST(more, add(left, no_row));
            if (!more)
                return false;
        }
    }
    return pairs.left.empty() ? Result<bool>(true) : check_pairs(chunk, pairs);
}

DataChunk JoinProbe::join_columns(const DataChunk& chunk, const Pairs& pairs, bool result) const {
    DataChunk joined;
    joined.size = pairs.left.size();
    joined.selection = SelectionVector::all(joined.size);
    const std::size_t width = left_types_.size();
    const auto column_at = [&](std::size_t position) {
        if (position < width)
            return chunk.columns[position].gather(pairs.left);
        const auto& column = table_.columns()[position - width];
        return keeps_left_ ? Column::gather_or_null(column, pairs.right)
                           : Column::gather(column, pairs.right);
    };
    if (result) {
        for (const std::size_t position : output_)
            joined.columns.push_back(column_at(position));
        return joined;
    }
    joined.columns.resize(width + table_.columns().size());
    for (const std::size_t position : condition_columns_)
        joined.columns[position] = column_at(position);
    return joined;
}

Result<bool> JoinProbe::check_pairs(const DataChunk& chunk, const Pairs& pairs) {
    SelectionVector selection = SelectionVector::all(pairs.left.size());
    if (keeps_left_)
        selection = selection.where([&](std::size_t pair) { return pairs.right[pair] != no_row; });
    std::optional<Vector> member;
    if (!condition_columns_.empty() || !node_.conditions.empty() || node_.member) {
        const DataChunk joined = join_columns(chunk, pairs, false);
        for (const bind::Expression& condition : node_.conditions)
            QUARRY_ASSIGN(selection, select_rows(condition, joined, selection));
        if (node_.member)
            QUARRY_ASSIGN(member, evaluate(*node_.member, joined, selection));
    }
    if (!gives_pairs_) {
        selection.for_each([&](std::size_t pair) {
            Answer& answer = answers_[pairs.left[pair]];
            const bool unknown = member && !member->is_valid(pair);
            if (unknown && answer == Answer::no) {
                answer = Answer::unknown;
            } else if (!unknown && (!member || member->at<std::uint8_t>(pair) != 0)) {
                answer = Answer::yes;
            }
        });
        return true;
    }

    Pairs kept;
    std::size_t next = 0;
    for (std::size_t pair = 0; pair < pairs.left.size(); ++pair) {
        const std::uint32_t left = pairs.left[pair];
        const std::uint32_t right = pairs.right[pair];
        const bool partners = next < selection.count() && selection[next] == pair;
        next += partners ? 1 : 0;
        if (partners) {
            if (node_.kind == JoinKind::single && answers_[left] == Answer::yes) {
                return fail(ErrorCode::cardinality,
                            "a subquery that is used as a value gave more than one row",
                            "use an aggregate function, or LIMIT 1", node_.where);
            }
            answers_[left] = Answer::yes;
            if (!used_.empty())
                used_[right] = 1;
        } else if (right != no_row || answers_[left] == Answer::yes) {
            continue;
        }
        kept.left.push_back(left);
        kept.right.push_back(right);
    }
    return kept.left.empty() ? Result<bool>(true) : next_.push(join_columns(chunk, kept, true));
}

Result<bool> JoinProbe::give_answers(DataChunk chunk) {
    if (node_.kind != JoinKind::mark) {
        const Answer wanted = node_.kind == JoinKind::semi ? Answer::yes : Answer::no;
        chunk.selection = chunk.selection.where([&](std::size_t row) { return answers_[row] == wanted; });
        if (chunk.selection.empty())
            return true;
    }
    std::vector<Vector> columns;
    columns.reserve(output_.size() + 1);
    for (const std::size_t position : output_)
        columns.push_back(chunk.columns[position]);
    if (node_.kind == JoinKind::mark) {
        Vector mark = Vector::create(Type{TypeId::boolean}, chunk.size);
        auto* const values = mark.mutable_values<std::uint8_t>();
        auto* const validity = node_.member ? mark.mutable_validity() : nullptr;
        for (std::size_t row = 0; row < chunk.size; ++row) {
            values[row] = truth(answers_[row] == Answer::yes);
            if (validity != nullptr)
                validity[row] = truth(answers_[row] != Answer::unknown);
        }
        columns.push_back(std::move(mark));
    }
    chunk.columns = std::move(columns);
    return next_.push(std::move(chunk));
}

Result<bool> JoinProbe::finish() {
    std::vector<std::uint32_t> rows;
    for (std::size_t row = 0; row < used_.size(); ++row) {
        if (used_[row] == 0)
            rows.push_back(static_cast<std::uint32_t>(row));
    }
    const std::size_t width = left_types_.size();
    for (std::size_t begin = 0; begin < rows.size(); begin += options_.vector_size) {
        DataChunk chunk;
        chunk.size = std::min(options_.vector_size, rows.size() - begin);
        chunk.selection = SelectionVector::all(chunk.size);
        const auto part = std::span<const std::uint32_t>(rows).subspan(begin, chunk.size);
        for (const std::size_t position : output_) {
            chunk.columns.push_back(position < width
                                        ? Vector::null(left_types_[position])
                                        : Column::gather(table_.columns()[position - width], part));
        }
        QUARRY_TRY_CONST(more, next_.push(std::move(chunk)));
        if (!more)
            return false;
    }
    return true;
}

} // namespace quarry::exec

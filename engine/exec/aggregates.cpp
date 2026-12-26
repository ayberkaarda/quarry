#include "engine/exec/aggregates.hpp"

#include "engine/common/text.hpp"
#include "engine/common/values.hpp"
#include "engine/exec/row_table.hpp"
#include "engine/exec/sums.hpp"

#include <format>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace quarry::exec {

namespace {

using bind::AggregateCall;
using bind::AggregateFunction;

/// Calls `function(row, group)` for the rows that are not null.
template <class Function>
void each_valid(std::span<const std::uint32_t> groups, const Vector& input, const SelectionVector& selection,
                Function function) {
    const bool any_null = input.has_validity();
    for (std::size_t index = 0; index < groups.size(); ++index) {
        const std::size_t row = selection[index];
        if (!any_null || input.is_valid(row))
            function(row, std::size_t{groups[index]});
    }
}

class CountAggregator : public Aggregator {
  public:
    explicit CountAggregator(bool all_rows) : all_rows_(all_rows) {}

    void resize(std::size_t groups) override { counts_.resize(groups); }
    Result<void> update(std::span<const std::uint32_t> groups, const Vector& input,
                        const SelectionVector& selection) override {
        if (all_rows_) {
            for (const std::uint32_t group : groups)
                ++counts_[group];
        } else {
            each_valid(groups, input, selection,
                       [&](std::size_t /*row*/, std::size_t group) { ++counts_[group]; });
        }
        return {};
    }
    Result<std::shared_ptr<const Column>> finish() override {
        auto result = std::make_shared<Column>(Type{TypeId::bigint});
        for (const std::int64_t count : counts_)
            result->append_value(count);
        return result;
    }

  private:
    bool all_rows_;
    std::vector<std::int64_t> counts_;
};

/// SUM and AVG of T. Whether they fail only depends on the final sum, never on the order of the rows.
template <class T>
class SumAggregator : public Aggregator {
  public:
    SumAggregator(const AggregateCall& call, const Type& input)
        : average_(call.function == AggregateFunction::average), type_(call.type), input_(input),
          where_(call.where) {}

    void resize(std::size_t groups) override { states_.resize(groups); }
    Result<void> update(std::span<const std::uint32_t> groups, const Vector& input,
                        const SelectionVector& selection) override {
        each_valid(groups, input, selection, [&](std::size_t row, std::size_t group) {
            State& state = states_[group];
            ++state.count;
            state.sum.add(input.at<T>(row));
        });
        return {};
    }
    Result<std::shared_ptr<const Column>> finish() override {
        auto result = std::make_shared<Column>(type_);
        for (const State& state : states_) {
            if (state.count == 0) {
                result->append_null();
            } else if constexpr (std::is_same_v<T, double>) {
                result->append_value(average_ ? state.sum.average(state.count) : state.sum.total());
            } else if (average_) {
                result->append_value(state.sum.to_double() / (static_cast<double>(state.count) *
                                                              power_of_ten(input_.scale).to_double()));
            } else {
                const std::optional<Int128> sum = state.sum.value();
                if (!sum || sum->magnitude() >= power_of_ten(type_.width).magnitude())
                    return too_large(state.sum);
                result->append_value(*sum);
            }
        }
        return result;
    }

  private:
    using Sum = std::conditional_t<std::is_same_v<T, double>, RealSum, ExactSum>;
    struct State {
        Sum sum{};
        std::int64_t count = 0;
    };

    [[nodiscard]] std::unexpected<Error> too_large(const ExactSum& sum) const {
        std::string text;
        if (const std::optional<Int128> value = sum.value()) {
            write_value<Int128>(text, Type::decimal(max_decimal_width, input_.scale), *value);
        } else {
            text = std::format("about {:.3g}", sum.to_double() / power_of_ten(input_.scale).to_double());
        }
        return fail(ErrorCode::overflow, std::format("sum: {} does not fit in {}", text, type_.to_string()),
                    "cast the values to DOUBLE", where_);
    }

    bool average_;
    Type type_;
    Type input_;
    SourceRange where_;
    std::vector<State> states_;
};

template <class T>
class ExtremeAggregator : public Aggregator {
  public:
    explicit ExtremeAggregator(const AggregateCall& call)
        : largest_(call.function == AggregateFunction::maximum), type_(call.type) {}

    void resize(std::size_t groups) override {
        best_.resize(groups);
        seen_.resize(groups);
    }
    Result<void> update(std::span<const std::uint32_t> groups, const Vector& input,
                        const SelectionVector& selection) override {
        each_valid(groups, input, selection, [&](std::size_t row, std::size_t group) {
            const T& value = input.at<T>(row);
            if (seen_[group] != 0) {
                const std::weak_ordering order = quarry::order<T>(value, best_[group]);
                if (largest_ ? order <= 0 : order >= 0)
                    return;
            }
            seen_[group] = 1;
            if constexpr (std::is_same_v<T, std::string_view>) {
                best_[group] = std::string(value);
            } else {
                best_[group] = value;
            }
        });
        return {};
    }
    Result<std::shared_ptr<const Column>> finish() override {
        auto result = std::make_shared<Column>(type_);
        for (std::size_t group = 0; group < best_.size(); ++group) {
            if (seen_[group] == 0) {
                result->append_null();
            } else {
                result->append_value<T>(best_[group]);
            }
        }
        return result;
    }

  private:
    bool largest_;
    Type type_;
    std::vector<std::conditional_t<std::is_same_v<T, std::string_view>, std::string, T>> best_;
    std::vector<std::uint8_t> seen_;
};

/// Hands every value on once for each group.
class DistinctAggregator : public Aggregator {
  public:
    DistinctAggregator(std::unique_ptr<Aggregator> next, const Type& type)
        : next_(std::move(next)), seen_({Type{TypeId::bigint}, type}) {}

    void resize(std::size_t groups) override { next_->resize(groups); }
    Result<void> update(std::span<const std::uint32_t> groups, const Vector& input,
                        const SelectionVector& selection) override {
        if (groups.empty())
            return {};
        const std::size_t size = selection[selection.count() - 1] + 1;
        Vector keys = Vector::create(Type{TypeId::bigint}, size);
        auto* const values = keys.mutable_values<std::int64_t>();
        for (std::size_t index = 0; index < groups.size(); ++index)
            values[selection[index]] = groups[index];
        std::vector<std::uint32_t> numbers;
        std::vector<std::uint32_t> added;
        seen_.find_or_add({keys, input}, selection, numbers, &added);
        std::vector<std::uint32_t> left;
        left.reserve(added.size());
        for (const std::uint32_t row : added)
            left.push_back(static_cast<std::uint32_t>(values[row]));
        return next_->update(left, input, SelectionVector::of(std::move(added)));
    }
    Result<std::shared_ptr<const Column>> finish() override { return next_->finish(); }

  private:
    std::unique_ptr<Aggregator> next_;
    RowTable seen_;
};

std::unique_ptr<Aggregator> make_plain(const AggregateCall& call, const Type& input) {
    if (call.function == AggregateFunction::count_rows || call.function == AggregateFunction::count) {
        return std::make_unique<CountAggregator>(call.function == AggregateFunction::count_rows);
    }
    return dispatch(input.physical(), [&]<class T>() -> std::unique_ptr<Aggregator> {
        const bool sum =
            call.function == AggregateFunction::sum || call.function == AggregateFunction::average;
        if constexpr (!std::is_same_v<T, std::string_view> && !std::is_same_v<T, std::uint8_t>) {
            if (sum)
                return std::make_unique<SumAggregator<T>>(call, input);
        }
        return std::make_unique<ExtremeAggregator<T>>(call);
    });
}

} // namespace

std::unique_ptr<Aggregator> make_aggregator(const AggregateCall& call, const Type& input) {
    auto result = make_plain(call, input);
    if (!call.distinct)
        return result;
    return std::make_unique<DistinctAggregator>(std::move(result), input);
}

} // namespace quarry::exec

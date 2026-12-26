#include "engine/exec/aggregates.hpp"

#include "engine/common/text.hpp"
#include "engine/common/values.hpp"
#include "engine/exec/kernels.hpp"
#include "engine/exec/sums.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>

namespace quarry::exec {

namespace {

using bind::AggregateCall;
using bind::AggregateFunction;

/// An aggregator with a state of its own type.
template <class State>
class StateAggregator : public Aggregator {
  public:
    static_assert(std::is_trivially_copyable_v<State> && alignof(State) <= 8);

    void place(RowLayout& layout) override { offset_ = layout.add_room(sizeof(State)); }

  protected:
    [[nodiscard]] State& state(std::byte* group) const { return *reinterpret_cast<State*>(group + offset_); }
    [[nodiscard]] const State& state(const std::byte* group) const {
        return *reinterpret_cast<const State*>(group + offset_);
    }
    [[nodiscard]] std::size_t offset() const { return offset_; }

  private:
    std::size_t offset_ = 0;
};

/// Calls `function(row, group)` for the rows that are not null.
template <class Function>
void each_valid(std::span<std::byte* const> groups, const Vector& input, const SelectionVector& selection,
                Function function) {
    const bool any_null = input.has_validity();
    for (std::size_t index = 0; index < groups.size(); ++index) {
        const std::size_t row = selection[index];
        if (!any_null || input.is_valid(row))
            function(row, groups[index]);
    }
}

class CountAggregator : public StateAggregator<std::int64_t> {
  public:
    explicit CountAggregator(bool all_rows) : all_rows_(all_rows) {}

    void update(std::span<std::byte* const> groups, const Vector& input, const SelectionVector& selection,
                const Texts& /*texts*/) const override {
        if (all_rows_) {
            for (std::byte* const group : groups)
                ++state(group);
        } else {
            each_valid(groups, input, selection,
                       [&](std::size_t /*row*/, std::byte* group) { ++state(group); });
        }
    }
    void combine(std::span<std::byte* const> into, std::span<const std::byte* const> from,
                 TextArena* /*texts*/) const override {
        for (std::size_t index = 0; index < into.size(); ++index)
            state(into[index]) += state(from[index]);
    }
    std::expected<Vector, GroupError> finish(std::span<const std::byte* const> groups,
                                             const Vector::Owner& /*owner*/) const override {
        Vector result = Vector::create(Type{TypeId::bigint}, groups.size());
        for (std::size_t index = 0; index < groups.size(); ++index)
            result.mutable_values<std::int64_t>()[index] = state(groups[index]);
        return result;
    }

  private:
    bool all_rows_;
};

template <class Sum>
struct SumState {
    Sum sum;
    std::int64_t count;
};

/// SUM and AVG of T. Whether they fail only depends on the final sum, never on the order of the rows.
template <class T>
class SumAggregator
    : public StateAggregator<SumState<std::conditional_t<std::is_same_v<T, double>, RealSum, ExactSum>>> {
  public:
    using GroupError = Aggregator::GroupError;

    SumAggregator(const AggregateCall& call, const Type& input)
        : average_(call.function == AggregateFunction::average), type_(call.type), input_(input),
          where_(call.where) {}

    void update(std::span<std::byte* const> groups, const Vector& input, const SelectionVector& selection,
                const Aggregator::Texts& /*texts*/) const override {
        const Reader<T> values(input);
        each_valid(groups, input, selection, [&](std::size_t row, std::byte* group) {
            auto& state = this->state(group);
            ++state.count;
            state.sum.add(values[row]);
        });
    }
    void combine(std::span<std::byte* const> into, std::span<const std::byte* const> from,
                 TextArena* /*texts*/) const override {
        for (std::size_t index = 0; index < into.size(); ++index) {
            const auto& other = this->state(from[index]);
            auto& state = this->state(into[index]);
            state.sum.add(other.sum);
            state.count += other.count;
        }
    }
    std::expected<Vector, GroupError> finish(std::span<const std::byte* const> groups,
                                             const Vector::Owner& /*owner*/) const override {
        Vector result = Vector::create(type_, groups.size());
        for (std::size_t index = 0; index < groups.size(); ++index) {
            const auto& state = this->state(groups[index]);
            if (state.count == 0) {
                result.mutable_validity()[index] = 0;
            } else if constexpr (std::is_same_v<T, double>) {
                result.mutable_values<double>()[index] =
                    average_ ? state.sum.average(state.count) : state.sum.total();
            } else if (average_) {
                result.mutable_values<double>()[index] =
                    state.sum.to_double() /
                    (static_cast<double>(state.count) * power_of_ten(input_.scale).to_double());
            } else {
                const std::optional<Int128> sum = state.sum.value();
                if (!sum || sum->magnitude() >= power_of_ten(type_.width).magnitude())
                    return std::unexpected(GroupError{index, too_large(state.sum)});
                result.mutable_values<Int128>()[index] = *sum;
            }
        }
        return result;
    }

  private:
    [[nodiscard]] Error too_large(const ExactSum& sum) const {
        std::string text;
        if (const std::optional<Int128> value = sum.value()) {
            write_value<Int128>(text, Type::decimal(max_decimal_width, input_.scale), *value);
        } else {
            text = std::format("about {:.3g}", sum.to_double() / power_of_ten(input_.scale).to_double());
        }
        return {ErrorCode::overflow, std::format("sum: {} does not fit in {}", text, type_.to_string()),
                "cast the values to DOUBLE", where_};
    }

    bool average_;
    Type type_;
    Type input_;
    SourceRange where_;
};

template <class T>
struct ExtremeState {
    T best;
    std::uint8_t seen;
};
struct TextState {
    std::string_view best;
    std::size_t capacity; // of the memory at `best`, which nobody else uses
    std::uint8_t seen;
};

/// MIN and MAX of T.
template <class T>
class ExtremeAggregator
    : public StateAggregator<
          std::conditional_t<std::is_same_v<T, std::string_view>, TextState, ExtremeState<T>>> {
    static constexpr bool is_text = std::is_same_v<T, std::string_view>;

  public:
    explicit ExtremeAggregator(const AggregateCall& call)
        : largest_(call.function == AggregateFunction::maximum), type_(call.type) {}

    void place(RowLayout& layout) override {
        StateAggregator<std::conditional_t<is_text, TextState, ExtremeState<T>>>::place(layout);
        if constexpr (is_text)
            layout.add_text(this->offset() + offsetof(TextState, best));
    }
    [[nodiscard]] bool keeps_text() const override { return is_text; }

    void update(std::span<std::byte* const> groups, const Vector& input, const SelectionVector& selection,
                const Aggregator::Texts& texts) const override {
        const Reader<T> values(input);
        each_valid(groups, input, selection, [&](std::size_t row, std::byte* group) {
            auto& state = this->state(group);
            if (state.seen != 0 && !is_better(values[row], state.best))
                return;
            state.seen = 1;
            if constexpr (is_text) {
                keep(state, values[row], texts(group));
            } else {
                state.best = values[row];
            }
        });
    }
    void combine(std::span<std::byte* const> into, std::span<const std::byte* const> from,
                 TextArena* texts) const override {
        for (std::size_t index = 0; index < into.size(); ++index) {
            const auto& other = this->state(from[index]);
            auto& state = this->state(into[index]);
            if (other.seen == 0 || (state.seen != 0 && !is_better(other.best, state.best)))
                continue;
            if constexpr (is_text) {
                state = {texts == nullptr ? other.best : texts->add(other.best), 0, 1};
            } else {
                state = other;
            }
        }
    }
    std::expected<Vector, Aggregator::GroupError> finish(std::span<const std::byte* const> groups,
                                                         const Vector::Owner& owner) const override {
        Vector result = Vector::create(type_, groups.size());
        for (std::size_t index = 0; index < groups.size(); ++index) {
            const auto& state = this->state(groups[index]);
            if (state.seen == 0) {
                result.mutable_validity()[index] = 0;
            } else {
                result.mutable_values<T>()[index] = state.best;
            }
        }
        if constexpr (is_text)
            result.keep(owner);
        return result;
    }

  private:
    [[nodiscard]] bool is_better(const T& value, const T& best) const {
        const std::weak_ordering order = quarry::order<T>(value, best);
        if constexpr (std::is_same_v<T, double>) {
            // The two zeros are equal, but they are written in different ways. The order of
            // the rows must not decide which one it is.
            if (order == 0)
                return std::signbit(value) != std::signbit(best) && std::signbit(value) != largest_;
        }
        return largest_ ? order > 0 : order < 0;
    }
    /// Uses the same memory again if it is large enough. Otherwise it takes at most twice the
    /// size of the text, so that a longer text now and then leaves little behind.
    static void keep(TextState& state, std::string_view value, TextArena& texts)
        requires is_text
    {
        char* place = const_cast<char*>(state.best.data()); // NOLINT(cppcoreguidelines-pro-type-const-cast)
        if (value.size() > state.capacity) {
            state.capacity = std::max(value.size(), state.capacity * 2);
            place = texts.allocate(state.capacity);
        }
        std::ranges::copy(value, place);
        state.best = {place, value.size()};
    }

    bool largest_;
    Type type_;
};

} // namespace

std::unique_ptr<Aggregator> make_aggregator(const AggregateCall& call, const Type& input) {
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

} // namespace quarry::exec

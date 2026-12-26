#include "engine/opt/estimate.hpp"

#include "engine/common/calendar.hpp"
#include "engine/common/text.hpp"
#include "engine/common/values.hpp"
#include "engine/opt/cost.hpp"
#include "engine/opt/failure.hpp"
#include "engine/opt/join_graph.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <ranges>
#include <set>
#include <utility>

namespace quarry::opt {

namespace {

using namespace bind;

// Shares for conditions about which nothing is known.
constexpr double guessed_equal = 0.1;
constexpr double guessed_other = 1.0 / 3;
// Groups for each row if nobody knows the number of different values.
constexpr double guessed_groups = 0.1;

/// A value that can be compared with others of its column. Dates and timestamps are days.
struct Point {
    bool is_text = false;
    double number = 0;
    std::string_view text;

    friend std::weak_ordering operator<=>(const Point& a, const Point& b) {
        return a.is_text ? a.text <=> b.text : order(a.number, b.number);
    }
    friend bool operator==(const Point& a, const Point& b) { return (a <=> b) == 0; }
};

template <class T>
Point make_point(const Type& type, const T& value) {
    if constexpr (std::is_same_v<T, std::string_view>) {
        return {true, 0, value};
    } else {
        double number = 0;
        if constexpr (std::is_same_v<T, Int128>) {
            number = value.to_double();
        } else {
            number = static_cast<double>(value);
        }
        if (type.is(TypeId::timestamp))
            number /= static_cast<double>(calendar::microseconds_per_day);
        if (type.is(TypeId::decimal))
            number /= power_of_ten(type.scale).to_double();
        return {false, number, {}};
    }
}

Point point_at(const Column& column, std::size_t row) {
    return dispatch(column.type().physical(),
                    [&]<class T>() { return make_point<T>(column.type(), column.values<T>()[row]); });
}

/// The value of a constant that is not null.
std::optional<Point> point_of(const Expression& expression) {
    if (expression.operation == Operation::cast && expression.type.is_number())
        return point_of(expression.arguments[0]);
    if (expression.operation != Operation::constant || !expression.value.is_valid(0))
        return std::nullopt;
    return dispatch(expression.type.physical(),
                    [&]<class T>() { return make_point<T>(expression.type, expression.value.at<T>(0)); });
}

/// The column below casts that keep the order of its values.
const Expression* column_below(const Expression& expression) {
    if (expression.operation == Operation::column)
        return &expression;
    if (expression.operation != Operation::cast)
        return nullptr;
    const auto kind = [](const Type& type) {
        const bool time = type.is(TypeId::date) || type.is(TypeId::timestamp);
        return type.is_number() ? 1 : time ? 2 : 0;
    };
    const Expression& inner = expression.arguments[0];
    return kind(inner.type) != 0 && kind(inner.type) == kind(expression.type) ? column_below(inner) : nullptr;
}

/// Between which of the parts of the histogram a value lies, as a share of all values.
/// With `after` also the values that are equal count.
double share_below(const Column& histogram, const Point& value, bool after) {
    std::size_t low = 0;
    std::size_t high = histogram.size();
    while (low < high) {
        const std::size_t middle = (low + high) / 2;
        const auto difference = point_at(histogram, middle) <=> value;
        (difference < 0 || (after && difference == 0)) ? low = middle + 1 : high = middle;
    }
    if (low == 0 || low == histogram.size())
        return low == 0 ? 0 : 1;
    const Point before = point_at(histogram, low - 1);
    const Point next = point_at(histogram, low);
    double part = 0.5;
    if (!value.is_text) {
        const double exact = (value.number - before.number) / (next.number - before.number);
        part = std::isfinite(exact) ? std::clamp(exact, 0.0, 1.0) : 0.5;
    }
    return (static_cast<double>(low - 1) + part) / static_cast<double>(histogram.size() - 1);
}

/// The share of the values that equal a constant.
double share_equal(const ColumnFacts& facts, const Point& value, Basis& basis) {
    const storage::ColumnStatistics& known = *facts.statistics;
    double listed = 0;
    const std::size_t count = known.common_counts.size();
    for (std::size_t index = 0; index < count; ++index) {
        const double share =
            static_cast<double>(known.common_counts[index]) / static_cast<double>(known.sampled);
        if (point_at(*known.common, index) == value) {
            basis = Basis::common_values;
            return share;
        }
        listed += share;
    }
    basis = Basis::distinct;
    const double others = std::max(facts.distinct - static_cast<double>(count), 0.0);
    const bool outside = value < point_at(*known.histogram, 0) ||
                         value > point_at(*known.histogram, known.histogram->size() - 1);
    if (others < 1 || outside)
        return 0;
    return std::max(1 - listed, 0.0) / others;
}

bool has_values(const ColumnFacts& facts) {
    return facts.statistics != nullptr && facts.statistics->sampled > 0 &&
           facts.statistics->histogram != nullptr && facts.statistics->histogram->size() > 0;
}

/// The share of pairs of values for which the first one is smaller, if the columns have
/// nothing to do with each other.
double share_less(const Column& first, const Column& second) {
    double sum = 0;
    for (std::size_t index = 0; index < second.size(); ++index)
        sum += share_below(first, point_at(second, index), false);
    return sum / static_cast<double>(second.size());
}

bool is_comparison(Operation operation) {
    return operation == Operation::equal || operation == Operation::not_equal ||
           operation == Operation::less || operation == Operation::less_equal ||
           operation == Operation::greater || operation == Operation::greater_equal;
}

/// The comparison with its sides exchanged.
Operation mirrored(Operation operation) {
    switch (operation) {
    case Operation::less:
        return Operation::greater;
    case Operation::less_equal:
        return Operation::greater_equal;
    case Operation::greater:
        return Operation::less;
    case Operation::greater_equal:
        return Operation::less_equal;
    default:
        return operation;
    }
}

/// The only column of an expression, or nothing if it has none or several.
std::optional<std::size_t> only_column(const Expression& expression) {
    std::optional<std::size_t> found;
    bool several = false;
    for_each_column(expression, [&](const Expression& column) {
        several = several || (found && *found != column.index);
        found = column.index;
    });
    return several ? std::nullopt : found;
}

/// The expression for a chunk that has only one column.
Expression at_front(Expression expression) {
    for_each_column(expression, [](Expression& column) { column.index = 0; });
    return expression;
}

DataChunk chunk_of(const std::shared_ptr<const Column>& column) {
    DataChunk chunk;
    chunk.size = column->size();
    chunk.selection = SelectionVector::all(chunk.size);
    chunk.columns.push_back(Column::slice(column, 0, chunk.size));
    return chunk;
}

/// The parts of `a AND b AND c`.
void add_parts(const Expression& condition, std::vector<const Expression*>& parts) {
    if (condition.operation != Operation::logical_and) {
        parts.push_back(&condition);
        return;
    }
    for (const Expression& argument : condition.arguments)
        add_parts(argument, parts);
}

using Uses = std::unordered_map<std::size_t, std::size_t>;

/// Counts how often the steps use each column. A step that only passes it on does not count.
// NOLINTNEXTLINE(misc-no-recursion)
void count_uses(const Plan& plan, Uses& uses) {
    if (const auto* project = std::get_if<Project>(&plan.node)) {
        for (std::size_t index = 0; index < project->expressions.size(); ++index) {
            if (!passes_on(plan, index))
                for_each_column(project->expressions[index],
                                [&](const Expression& column) { ++uses[column.index]; });
        }
    } else {
        for_each_expression(plan, [&](const Expression& expression) {
            for_each_column(expression, [&](const Expression& column) { ++uses[column.index]; });
        });
    }
    if (const auto* sort = std::get_if<Sort>(&plan.node)) {
        for (const SortKey& key : sort->keys)
            ++uses[key.column];
    }
    const bool by_position = std::holds_alternative<UnionAll>(plan.node);
    for (const PlanPtr& input : plan.inputs) {
        if (by_position) {
            for (const PlanColumn& column : input->columns)
                ++uses[column.id];
        }
        count_uses(*input, uses);
    }
}

} // namespace

bool passes_on(const Plan& project, std::size_t index) {
    const Expression& expression = std::get<Project>(project.node).expressions[index];
    return expression.operation == Operation::column && expression.index == project.columns[index].id;
}
bool only_passes_on(const Plan& project) {
    return std::ranges::all_of(std::views::iota(std::size_t{0}, project.columns.size()),
                               [&](std::size_t index) { return passes_on(project, index); });
}

/// The part of the values of a column that its bounds leave, in shares of all values.
struct Estimator::Interval {
    double from = 0;
    double to = 1;
    Basis basis = Basis::histogram;
};

std::string_view name_of(StatisticsUse use) {
    switch (use) {
    case StatisticsUse::none:
        return "none";
    case StatisticsUse::wrong:
        return "wrong";
    case StatisticsUse::real:
        break;
    }
    return "real";
}

std::string_view name_of(Basis basis) {
    switch (basis) {
    case Basis::counted:
        return "counted";
    case Basis::common_values:
        return "common values";
    case Basis::histogram:
        return "histogram";
    case Basis::distinct:
        return "distinct values";
    case Basis::sample:
        return "sample";
    case Basis::spread:
        return "spread";
    case Basis::guess:
        break;
    }
    return "guess";
}

double drawn(double distinct, double rows, double all_rows) {
    if (distinct <= 1 || rows >= all_rows)
        return distinct;
    // A value is lost if the condition leaves none of its rows.
    return distinct * -std::expm1(all_rows / distinct * std::log1p(-rows / all_rows));
}

const StepEstimate* Estimator::find(const Plan& plan) const {
    const auto found = steps_.find(&plan);
    return found == steps_.end() ? nullptr : &found->second;
}

const ColumnFacts& Estimator::facts(std::size_t column) const {
    static const ColumnFacts nothing;
    const auto found = facts_.find(column);
    return found == facts_.end() ? nothing : found->second;
}

void Estimator::begin(const Plan& root) {
    uses_.clear();
    count_uses(root, uses_);
    for (const PlanColumn& column : root.columns)
        ++uses_[column.id];
}

std::vector<bool> Estimator::used_above(const Plan& part) const {
    std::vector<bool> used(part.columns.size(), true);
    if (uses_.empty())
        return used;
    Uses inside;
    count_uses(part, inside);
    for (std::size_t index = 0; index < used.size(); ++index) {
        const auto all = uses_.find(part.columns[index].id);
        const auto own = inside.find(part.columns[index].id);
        used[index] = all != uses_.end() && (own == inside.end() || own->second < all->second);
    }
    return used;
}

void Estimator::begin_side(const Plan& side) {
    // Pruning can put a projection on top.
    const Plan* step = &side;
    while (std::holds_alternative<Project>(step->node) && only_passes_on(*step))
        step = step->inputs[0].get();
    auto& known = sides_[step];
    for (const PlanColumn& column : side.columns)
        facts_[column.id] = known.try_emplace(column.id, facts(column.id)).first->second;
}

// ---- steps

// NOLINTNEXTLINE(misc-no-recursion)
double Estimator::rows(const Plan& plan) {
    if (const StepEstimate* known = find(plan))
        return known->rows;
    if (JoinGraph::begins_at(plan)) {
        estimate_joins(plan);
        return steps_.at(&plan).rows;
    }
    for (const PlanPtr& input : plan.inputs)
        rows(*input);
    StepEstimate step = estimate(plan);
    step.rows = std::max(step.rows, 1.0);
    return steps_.insert_or_assign(&plan, std::move(step)).first->second.rows;
}

StepEstimate Estimator::estimate(const Plan& plan) {
    const auto input = [&] { return rows(*plan.inputs[0]); };
    if (const auto* scan = std::get_if<Scan>(&plan.node))
        return estimate_scan(*scan, plan);
    if (const auto* filter = std::get_if<Filter>(&plan.node))
        return estimate_filter(*filter, plan);
    if (const auto* project = std::get_if<Project>(&plan.node))
        return estimate_project(*project, plan);
    if (const auto* aggregate = std::get_if<Aggregate>(&plan.node))
        return estimate_aggregate(*aggregate, plan);
    if (const auto* sort = std::get_if<Sort>(&plan.node)) {
        StepEstimate step{.rows = input()};
        step.nanoseconds = cost::sort(step.rows, static_cast<double>(sort->keys.size()));
        for (const PlanColumn& column : plan.columns)
            step.nanoseconds += step.rows * cost::copy(column.type);
        if (sort->most)
            step.rows = std::min(step.rows, static_cast<double>(*sort->most));
        return step;
    }
    if (const auto* limit = std::get_if<Limit>(&plan.node)) {
        StepEstimate step{.rows = std::max(input() - static_cast<double>(limit->offset), 0.0)};
        if (limit->count)
            step.rows = std::min(step.rows, static_cast<double>(*limit->count));
        return step;
    }
    if (std::holds_alternative<UnionAll>(plan.node)) {
        StepEstimate step{.rows = 0};
        for (const PlanPtr& part : plan.inputs)
            step.rows += rows(*part);
        for (std::size_t index = 0; index < plan.columns.size(); ++index) {
            ColumnFacts facts{.table_rows = step.rows};
            bool known = true;
            for (const PlanPtr& part : plan.inputs) {
                const ColumnFacts& own = this->facts(part->columns[index].id);
                known = known && own.distinct > 0;
                facts.distinct += own.distinct;
                facts.nulls += own.nulls * rows(*part) / step.rows;
            }
            if (!known)
                facts.distinct = 0;
            facts_[plan.columns[index].id] = facts;
        }
        return step;
    }
    return {};
}

StepEstimate Estimator::estimate_scan(const Scan& scan, const Plan& plan) {
    const storage::Table& table = *scan.table;
    StepEstimate step{.rows = static_cast<double>(table.rows)};
    std::uint64_t random = hash(std::string_view(table.name));
    if (use_ == StatisticsUse::wrong) {
        static constexpr std::array<double, 5> factors = {0.001, 0.1, 1, 30, 10'000};
        step.rows = std::max(step.rows * factors.at(random % factors.size()), 1.0);
    }
    ++scans_;
    for (std::size_t index = 0; index < plan.columns.size(); ++index) {
        ColumnFacts facts{.table_rows = step.rows, .scan = scans_};
        if (table.statistics && use_ != StatisticsUse::none) {
            const storage::ColumnStatistics& known = table.statistics->columns[scan.columns[index]];
            facts.distinct = std::max(static_cast<double>(known.distinct), 1.0);
            facts.nulls =
                table.rows == 0 ? 0 : static_cast<double>(known.nulls) / static_cast<double>(table.rows);
            facts.statistics = &known;
        }
        if (use_ == StatisticsUse::wrong) {
            random = mix(random, index + 1);
            facts.distinct = std::pow(10.0, static_cast<double>(random % 9));
        }
        facts_[plan.columns[index].id] = facts;
        if (table.stored) {
            step.nanoseconds +=
                step.rows * (plan.columns[index].type.is(TypeId::varchar) ? constants::stored_text
                                                                          : constants::stored_number);
        }
    }
    return step;
}

StepEstimate Estimator::estimate_filter(const Filter& filter, const Plan& plan) {
    const double input = rows(*plan.inputs[0]);
    StepEstimate step;
    take_basis();
    double left = input;
    for (const Expression& condition : filter.conditions) {
        // Later conditions only see the rows that the ones before them leave.
        step.nanoseconds += left * cost::compute(condition);
        left *= share_of(std::span(&condition, 1));
    }
    take_basis();
    const double share = share_of(filter.conditions, texts_ == nullptr ? nullptr : &step.notes);
    step.rows = input * share;
    step.basis = take_basis();
    // A condition on a key also says how many different keys are left.
    for (const Expression& condition : filter.conditions) {
        const auto column = only_column(condition);
        if (!column)
            continue;
        ColumnFacts& facts = facts_[*column];
        if (facts.distinct > 1)
            facts.distinct = std::max(facts.distinct * share_of(std::span(&condition, 1)), 1.0);
    }
    take_basis();
    return step;
}

StepEstimate Estimator::estimate_project(const Project& project, const Plan& plan) {
    StepEstimate step{.rows = rows(*plan.inputs[0])};
    for (std::size_t index = 0; index < project.expressions.size(); ++index) {
        const Expression& expression = project.expressions[index];
        step.nanoseconds += step.rows * cost::compute(expression);
        ColumnFacts facts;
        if (expression.operation == Operation::column) {
            facts = this->facts(expression.index);
        } else {
            facts.distinct = distinct_of(expression);
            facts.nulls = nulls_of(expression);
            facts.table_rows = step.rows;
        }
        facts_[plan.columns[index].id] = facts;
    }
    return step;
}

double Estimator::groups_of(const std::vector<Expression>& groups, double rows) {
    // Columns of one table have no more combinations than the table has rows.
    std::map<std::size_t, std::pair<double, double>> scans; // combinations, and rows of the table
    double others = 1;
    for (const Expression& group : groups) {
        double distinct = distinct_of(group);
        if (distinct == 0) {
            note(Basis::guess);
            distinct = std::max(rows * guessed_groups, 1.0);
        } else {
            note(Basis::distinct);
        }
        const auto column = only_column(group);
        const ColumnFacts& from = facts(column.value_or(std::numeric_limits<std::size_t>::max()));
        if (from.scan == 0) {
            others *= distinct;
            continue;
        }
        auto& [combinations, table_rows] = scans.try_emplace(from.scan, 1, from.table_rows).first->second;
        combinations = std::min(combinations * distinct, table_rows);
    }
    double all = others;
    for (const auto& [scan, counts] : scans)
        all = std::min(all * counts.first, 1e100);
    // Joins can repeat the rows of a table. Then nearly all of its values are there.
    const bool one_table = scans.size() == 1 && others == 1;
    const double all_rows =
        one_table ? std::max(scans.begin()->second.second, rows) : std::max(all, rows) * 10;
    return std::min(drawn(all, rows, all_rows), rows);
}

StepEstimate Estimator::estimate_aggregate(const Aggregate& aggregate, const Plan& plan) {
    const double input = rows(*plan.inputs[0]);
    take_basis();
    StepEstimate step{.rows =
                          aggregate.groups.empty() ? 1 : std::max(groups_of(aggregate.groups, input), 1.0)};
    step.basis = take_basis();
    step.nanoseconds = (input * constants::group_row) + (step.rows * constants::group);
    for (std::size_t index = 0; index < aggregate.groups.size(); ++index) {
        const Expression& group = aggregate.groups[index];
        step.nanoseconds += input * (constants::key + cost::compute(group));
        ColumnFacts facts{.distinct = distinct_of(group), .nulls = nulls_of(group), .table_rows = step.rows};
        if (group.operation == Operation::column)
            facts = this->facts(group.index);
        if (aggregate.groups.size() == 1) {
            // Every value comes once.
            facts.table_rows = step.rows;
            facts.nulls = std::min(facts.nulls, 1 / step.rows);
        }
        facts_[plan.columns[index].id] = facts;
    }
    const double members = input / step.rows;
    for (std::size_t index = 0; index < aggregate.calls.size(); ++index) {
        const AggregateCall& call = aggregate.calls[index];
        step.nanoseconds += input * (constants::call + (call.argument ? cost::compute(*call.argument) : 0));
        ColumnFacts facts{.table_rows = step.rows};
        // The rows of a group are as if they were drawn: their number has the same mean and
        // variance. So a sum has the mean n * m and the variance n * (d * d + m * m).
        if (call.function == AggregateFunction::count_rows || call.function == AggregateFunction::count) {
            facts.spread = {members, std::sqrt(members)};
        } else if (const Expression* argument = call.argument ? column_below(*call.argument) : nullptr;
                   argument != nullptr && !call.distinct && !argument->type.is(TypeId::varchar) &&
                   has_values(this->facts(argument->index))) {
            const Column& values = *this->facts(argument->index).statistics->histogram;
            double sum = 0;
            double squares = 0;
            for (std::size_t row = 0; row < values.size(); ++row) {
                const double value = point_at(values, row).number;
                sum += value;
                squares += value * value;
            }
            const auto count = static_cast<double>(values.size());
            const double mean = sum / count;
            const double variance = std::max((squares / count) - (mean * mean), 0.0);
            if (call.function == AggregateFunction::sum) {
                facts.spread = {members * mean, std::sqrt(members * (variance + (mean * mean)))};
            } else if (call.function == AggregateFunction::average) {
                facts.spread = {mean, std::sqrt(variance / members)};
            }
            if (facts.spread && !std::isfinite(facts.spread->mean + facts.spread->deviation))
                facts.spread.reset();
        }
        facts_[plan.columns[aggregate.groups.size() + index].id] = facts;
    }
    return step;
}

void Estimator::estimate_joins(const Plan& plan) {
    const JoinGraph graph(plan, *this);
    for (const JoinGraph::Node& node : graph.nodes())
        steps_.insert_or_assign(node.plan, graph.estimate(node));
}

// ---- conditions

Truth Estimator::guess(double share) {
    note(Basis::guess);
    return {share, 0};
}

double Estimator::nulls_of(const Expression& expression) const {
    if (expression.operation == Operation::constant)
        return expression.value.is_valid(0) ? 0 : 1;
    if (expression.operation == Operation::coalesce)
        return 0;
    double some = 1;
    for_each_column(expression, [&](const Expression& column) { some *= 1 - facts(column.index).nulls; });
    return 1 - some;
}

double Estimator::distinct_of(const Expression& expression) {
    if (const Expression* column = column_below(expression))
        return facts(column->index).distinct;
    if (expression.operation == Operation::constant)
        return 1;
    if (const auto column = only_column(expression)) {
        const ColumnFacts& known = facts(*column);
        if (!has_values(known))
            return known.distinct;
        const auto values = evaluate_(at_front(expression), chunk_of(known.statistics->histogram));
        if (!values)
            return known.distinct;
        const std::size_t count = known.statistics->histogram->size();
        std::set<std::string> different;
        for (std::size_t row = 0; row < count; ++row)
            different.insert(to_text(*values, row));
        // Many equal results mean that there are few values, as for the year of a date.
        const auto found = static_cast<double>(different.size());
        return found < 0.75 * static_cast<double>(std::min(count, static_cast<std::size_t>(known.distinct)))
                   ? std::min(found, known.distinct)
                   : known.distinct;
    }
    double product = 1;
    for_each_column(expression, [&](const Expression& column) {
        product = std::min(product * facts(column.index).distinct, 1e100);
    });
    return product;
}

std::optional<std::pair<std::size_t, Estimator::Interval>> Estimator::bounds_of(const Expression& condition) {
    const auto& sides = condition.arguments;
    const bool between = condition.operation == Operation::between;
    if (use_ == StatisticsUse::wrong ||
        (!between && (!is_comparison(condition.operation) || condition.operation == Operation::equal ||
                      condition.operation == Operation::not_equal))) {
        return std::nullopt;
    }
    const Expression* column = column_below(sides[0]);
    const bool exchanged = column == nullptr && !between;
    if (exchanged)
        column = column_below(sides[1]);
    if (column == nullptr || !has_values(facts(column->index)))
        return std::nullopt;
    const ColumnFacts& known = facts(column->index);
    const Column& histogram = *known.statistics->histogram;
    const auto below = [&](const Point& value) { return share_below(histogram, value, false); };
    const auto up_to = [&](const Point& value) {
        Basis basis{};
        return std::min(
            std::max(share_below(histogram, value, true), below(value) + share_equal(known, value, basis)),
            1.0);
    };
    const auto first = point_of(sides[exchanged ? 0 : 1]);
    const auto second = between ? point_of(sides[2]) : first;
    if (!first || !second)
        return std::nullopt;
    Interval interval;
    if (between) {
        interval.from = below(*first);
        interval.to = up_to(*second);
        return std::pair(column->index, interval);
    }
    switch (exchanged ? mirrored(condition.operation) : condition.operation) {
    case Operation::less:
        interval.to = below(*first);
        break;
    case Operation::less_equal:
        interval.to = up_to(*first);
        break;
    case Operation::greater:
        interval.from = up_to(*first);
        break;
    default:
        interval.from = below(*first);
        break;
    }
    return std::pair(column->index, interval);
}

Truth Estimator::compare(const Expression& condition) {
    const Expression* left = column_below(condition.arguments[0]);
    const Expression* right = column_below(condition.arguments[1]);
    Operation operation = condition.operation;
    const Expression* other = &condition.arguments[1];
    if (left == nullptr && right != nullptr) {
        std::swap(left, right);
        operation = mirrored(operation);
        other = &condition.arguments[0];
    }
    const auto turned = [&](double share, double nulls) {
        if (operation == Operation::not_equal)
            share = 1 - share;
        return Truth{share * (1 - nulls), nulls};
    };
    const bool equality = operation == Operation::equal || operation == Operation::not_equal;
    if (left != nullptr && right != nullptr) {
        const ColumnFacts& a = facts(left->index);
        const ColumnFacts& b = facts(right->index);
        const double nulls = 1 - ((1 - a.nulls) * (1 - b.nulls));
        if (equality && (a.distinct > 0 || b.distinct > 0)) {
            note(Basis::distinct);
            return turned(1 / std::max(a.distinct, b.distinct), nulls);
        }
        if (!equality && has_values(a) && has_values(b)) {
            note(Basis::histogram);
            const double less = share_less(*a.statistics->histogram, *b.statistics->histogram);
            const bool smaller = operation == Operation::less || operation == Operation::less_equal;
            return turned(smaller ? less : 1 - less, nulls);
        }
        const Truth unknown = guess(equality ? guessed_equal : guessed_other);
        return equality ? turned(unknown.yes, 0) : unknown;
    }
    const auto value = left == nullptr ? std::nullopt : point_of(*other);
    if (value) {
        const ColumnFacts& known = facts(left->index);
        if (known.spread && !value->is_text) {
            note(Basis::spread);
            if (equality)
                return turned(1 / std::max(1.0, 2.5 * known.spread->deviation), 0);
            const double distance = known.spread->deviation > 0
                                        ? (value->number - known.spread->mean) / known.spread->deviation
                                        : (value->number < known.spread->mean ? -10.0 : 10.0);
            const double above = std::erfc(distance / std::sqrt(2.0)) / 2;
            const bool greater = operation == Operation::greater || operation == Operation::greater_equal;
            return {greater ? above : 1 - above, 0};
        }
        if (has_values(known) && equality) {
            Basis basis{};
            const double share = share_equal(known, *value, basis);
            note(basis);
            return turned(share, known.nulls);
        }
        if (known.distinct > 0 && equality) {
            note(Basis::distinct);
            return turned(1 / known.distinct, known.nulls);
        }
    }
    if (const auto known = sample(condition))
        return *known;
    const Truth unknown = guess(equality ? guessed_equal : guessed_other);
    return equality ? turned(unknown.yes, 0) : unknown;
}

std::optional<Truth> Estimator::sample(const Expression& condition) {
    const auto column = only_column(condition);
    if (!column || !has_values(facts(*column)) || can_fail(condition))
        return std::nullopt;
    const ColumnFacts& known = facts(*column);
    const storage::ColumnStatistics& values = *known.statistics;
    const Expression moved = at_front(condition);
    Truth truth{0, 0};
    double listed = 0;
    if (!values.common_counts.empty()) {
        const auto answers = evaluate_(moved, chunk_of(values.common));
        if (!answers)
            return std::nullopt;
        for (std::size_t row = 0; row < values.common_counts.size(); ++row) {
            const double share =
                static_cast<double>(values.common_counts[row]) / static_cast<double>(values.sampled);
            listed += share;
            if (!answers->is_valid(row)) {
                truth.null += share;
            } else if (answers->at<std::uint8_t>(row) != 0) {
                truth.yes += share;
            }
        }
    }
    const auto listed_values = static_cast<double>(values.common_counts.size());
    if (static_cast<double>(known.statistics->distinct) > listed_values && listed < 1) {
        const auto answers = evaluate_(moved, chunk_of(values.histogram));
        if (!answers)
            return std::nullopt;
        std::vector<Point> common;
        common.reserve(values.common_counts.size());
        for (std::size_t row = 0; row < values.common_counts.size(); ++row)
            common.push_back(point_at(*values.common, row));
        double yes = 0;
        double null = 0;
        double all = 0;
        for (std::size_t row = 0; row < values.histogram->size(); ++row) {
            if (std::ranges::contains(common, point_at(*values.histogram, row)))
                continue;
            ++all;
            const bool valid = answers->is_valid(row);
            null += valid ? 0 : 1;
            yes += valid && answers->at<std::uint8_t>(row) != 0 ? 1 : 0;
        }
        // The sample is small. That nothing was found only means that it is rare.
        yes = std::max(yes, 0.5);
        all = std::max(all, 1.0);
        truth.yes += (1 - listed) * std::min(yes / all, 1.0);
        truth.null += (1 - listed) * null / all;
    }
    note(Basis::sample);
    return Truth{truth.yes * (1 - known.nulls), known.nulls + (truth.null * (1 - known.nulls))};
}

// NOLINTNEXTLINE(misc-no-recursion)
Truth Estimator::truth_of(const Expression& condition) {
    const auto& arguments = condition.arguments;
    if (use_ == StatisticsUse::wrong) {
        static constexpr std::array<double, 5> shares = {1e-6, 0.001, 0.1, 0.5, 1};
        return guess(shares.at(condition.hash() % shares.size()));
    }
    switch (condition.operation) {
    case Operation::constant:
        if (!condition.value.is_valid(0))
            return {0, 1};
        return {condition.value.at<std::uint8_t>(0) != 0 ? 1.0 : 0.0, 0};
    case Operation::column:
        if (const auto truth = facts(condition.index).truth) {
            note(Basis::distinct);
            return {*truth, 0};
        }
        break;
    case Operation::logical_not: {
        const Truth inner = truth_of(arguments[0]);
        return {std::max(1 - inner.yes - inner.null, 0.0), inner.null};
    }
    case Operation::logical_and: {
        std::vector<const Expression*> parts;
        add_parts(condition, parts);
        return all_of(parts);
    }
    case Operation::logical_or: {
        const Truth a = truth_of(arguments[0]);
        const Truth b = truth_of(arguments[1]);
        const double yes = 1 - ((1 - a.yes) * (1 - b.yes));
        const double no = std::max(1 - a.yes - a.null, 0.0) * std::max(1 - b.yes - b.null, 0.0);
        return {yes, std::max(1 - no - yes, 0.0)};
    }
    case Operation::is_null:
        note(facts(only_column(arguments[0]).value_or(0)).table_rows > 0 ? Basis::counted : Basis::guess);
        return {nulls_of(arguments[0]), 0};
    case Operation::in_list: {
        const Expression* column = column_below(arguments[0]);
        if (column == nullptr || facts(column->index).distinct == 0)
            break;
        const ColumnFacts& known = facts(column->index);
        double yes = 0;
        double null = known.nulls;
        for (std::size_t index = 1; index < arguments.size(); ++index) {
            const auto value = point_of(arguments[index]);
            Basis basis = Basis::distinct;
            if (value && has_values(known)) {
                yes += share_equal(known, *value, basis);
            } else if (value) {
                yes += 1 / known.distinct;
            } else {
                null = 1; // a null in the list, or something that is no constant
            }
            note(basis);
        }
        yes = std::min(yes, 1.0) * (1 - known.nulls);
        return {yes, std::min(null, 1 - yes)};
    }
    default:
        if (const auto bounds = bounds_of(condition)) {
            const double nulls = facts(bounds->first).nulls;
            note(bounds->second.basis);
            return {std::max(bounds->second.to - bounds->second.from, 0.0) * (1 - nulls), nulls};
        }
        if (is_comparison(condition.operation))
            return compare(condition);
        break;
    }
    if (const auto known = sample(condition))
        return *known;
    return guess(guessed_other);
}

double Estimator::share_of(std::span<const Expression> conditions, std::vector<ShareNote>* notes) {
    std::vector<const Expression*> parts;
    for (const Expression& condition : conditions)
        add_parts(condition, parts);
    return all_of(parts, notes).yes;
}

// NOLINTNEXTLINE(misc-no-recursion)
Truth Estimator::all_of(std::span<const Expression* const> conditions, std::vector<ShareNote>* notes) {
    double yes = 1;
    double not_false = 1;
    std::map<std::size_t, std::pair<Interval, std::string>> intervals;
    const auto text = [&](const Expression& condition) {
        return notes == nullptr || texts_ == nullptr ? std::string() : texts_->text(condition);
    };
    const auto add = [&](Truth truth, Basis basis, std::string condition) {
        truth.yes = std::clamp(truth.yes, 0.0, 1.0);
        yes *= truth.yes;
        not_false *= std::min(truth.yes + truth.null, 1.0);
        note(basis);
        if (notes != nullptr)
            notes->push_back({std::move(condition), truth.yes, basis});
    };
    for (const Expression* condition : conditions) {
        if (const auto bounds = bounds_of(*condition)) {
            const auto [found, added] =
                intervals.try_emplace(bounds->first, bounds->second, text(*condition));
            if (!added) {
                Interval& all = found->second.first;
                all.from = std::max(all.from, bounds->second.from);
                all.to = std::min(all.to, bounds->second.to);
                found->second.second += " AND " + text(*condition);
            }
            continue;
        }
        const Basis before = take_basis();
        const Truth own = truth_of(*condition);
        const Basis basis = take_basis();
        note(before);
        add(own, basis, text(*condition));
    }
    for (auto& [column, interval] : intervals) {
        const double part = std::max(interval.first.to - interval.first.from, 0.0);
        const double nulls = facts(column).nulls;
        add({part * (1 - nulls), nulls}, interval.first.basis, std::move(interval.second));
    }
    return {yes, std::max(not_false - yes, 0.0)};
}

// ---- costs

double cost::compute(const Expression& expression) {
    double sum = 0;
    if (expression.operation != Operation::constant && expression.operation != Operation::column) {
        bool text = expression.type.is(TypeId::varchar);
        for (const Expression& argument : expression.arguments)
            text = text || argument.type.is(TypeId::varchar);
        sum = text ? constants::text_operation : constants::operation;
    }
    for (const Expression& argument : expression.arguments)
        sum += compute(argument);
    return sum;
}

} // namespace quarry::opt

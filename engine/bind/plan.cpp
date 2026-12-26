#include "engine/bind/plan.hpp"

#include <algorithm>
#include <format>
#include <utility>

namespace quarry::bind {

namespace {

/// More than any query needs, but few enough for the stack and for many copies.
constexpr std::size_t max_replaced = 500;

std::size_t count_nodes(const Expression& expression) {
    std::size_t count = 1;
    for (const Expression& argument : expression.arguments)
        count += count_nodes(argument);
    return count;
}

void replace(Expression& expression, const Replacements& replacements, std::size_t& added) {
    if (added > max_replaced)
        return;
    if (expression.operation == Operation::column) {
        const auto found = replacements.find(expression.index);
        if (found == replacements.end())
            return;
        added += count_nodes(found->second) - 1;
        expression = found->second;
        return;
    }
    for (Expression& argument : expression.arguments)
        replace(argument, replacements, added);
}

using Positions = std::map<std::size_t, std::size_t>;

/// The first position of each column, counted from `begin`.
void add_positions(Positions& positions, const std::vector<PlanColumn>& columns, std::size_t begin) {
    for (std::size_t index = 0; index < columns.size(); ++index)
        positions.emplace(columns[index].id, begin + index);
}

Result<void> place(Expression& expression, const Positions& positions) {
    const SourceRange where = expression.where;
    bool missing = false;
    for_each_column(expression, [&](Expression& column) {
        const auto found = positions.find(column.index);
        missing = missing || found == positions.end();
        if (found != positions.end())
            column.index = found->second;
    });
    if (missing)
        return fail(ErrorCode::unsupported, "this query cannot be planned", {}, where);
    return {};
}

} // namespace

PlanPtr make_plan(decltype(Plan::node) node, PlanPtr input, std::vector<PlanColumn> columns) {
    auto plan = std::make_unique<Plan>();
    plan->node = std::move(node);
    if (input)
        plan->inputs.push_back(std::move(input));
    plan->columns = std::move(columns);
    return plan;
}

PlanPtr make_filter(PlanPtr input, std::vector<Expression> conditions) {
    if (conditions.empty())
        return input;
    auto columns = input->columns;
    return make_plan(Filter{std::move(conditions)}, std::move(input), std::move(columns));
}

PlanPtr make_join(Join join, PlanPtr left, PlanPtr right, std::optional<PlanColumn> mark) {
    auto plan = std::make_unique<Plan>();
    if (mark)
        plan->columns.push_back(std::move(*mark));
    plan->node = std::move(join);
    plan->inputs.push_back(std::move(left));
    plan->inputs.push_back(std::move(right));
    update_columns(*plan);
    return plan;
}

Expression make_column(const PlanColumn& column, SourceRange where) {
    return make_column(column.id, column.type, where);
}

bool has_column(const std::vector<PlanColumn>& columns, std::size_t id) {
    return std::ranges::find(columns, id, &PlanColumn::id) != columns.end();
}

void update_columns(Plan& plan) {
    if (std::holds_alternative<Filter>(plan.node) || std::holds_alternative<Sort>(plan.node) ||
        std::holds_alternative<Limit>(plan.node)) {
        plan.columns = plan.inputs[0]->columns;
        return;
    }
    const auto* join = std::get_if<Join>(&plan.node);
    if (join == nullptr)
        return;
    std::vector<PlanColumn> columns = plan.inputs[0]->columns;
    if (join->kind == JoinKind::mark) {
        columns.push_back(std::move(plan.columns.back()));
    } else if (join->kind != JoinKind::semi && join->kind != JoinKind::anti) {
        const auto& right = plan.inputs[1]->columns;
        columns.insert(columns.end(), right.begin(), right.end());
    }
    plan.columns = std::move(columns);
}

Result<void> replace_columns(Expression& expression, const Replacements& replacements) {
    if (replacements.empty())
        return {};
    const SourceRange where = expression.where;
    std::size_t added = 0;
    replace(expression, replacements, added);
    if (added <= max_replaced)
        return {};
    return fail(ErrorCode::limit, "this expression becomes too large", {}, where);
}

namespace {

Result<void> check_depth(const Plan& plan, std::size_t left) {
    if (left == 0) {
        return fail(
            ErrorCode::limit,
            std::format("the plan of this query has more than {} steps below each other", max_plan_depth));
    }
    Result<void> done;
    for_each_expression(plan, [&](const Expression& expression) {
        if (done && depth_of(expression, max_expression_depth) > max_expression_depth) {
            done = fail(
                ErrorCode::limit,
                std::format("this expression gets more than {} levels in the plan", max_expression_depth), {},
                expression.where);
        }
    });
    for (const PlanPtr& input : plan.inputs) {
        if (done)
            done = check_depth(*input, left - 1);
    }
    return done;
}

} // namespace

Result<void> check_depth(const Plan& plan) { return check_depth(plan, max_plan_depth); }

Result<void> place_columns(Plan& plan) {
    for (const PlanPtr& input : plan.inputs)
        QUARRY_CHECK(place_columns(*input));
    Positions positions;
    Positions right;
    if (!plan.inputs.empty())
        add_positions(positions, plan.inputs[0]->columns, 0);
    if (auto* join = std::get_if<Join>(&plan.node)) {
        add_positions(right, plan.inputs[1]->columns, 0);
        for (JoinKey& key : join->keys) {
            QUARRY_CHECK(place(key.left, positions));
            QUARRY_CHECK(place(key.right, right));
        }
        add_positions(positions, plan.inputs[1]->columns, plan.inputs[0]->columns.size());
        for (Expression& condition : join->conditions)
            QUARRY_CHECK(place(condition, positions));
        if (join->member)
            QUARRY_CHECK(place(*join->member, positions));
        return {};
    }
    if (auto* sort = std::get_if<Sort>(&plan.node)) {
        for (SortKey& key : sort->keys) {
            const auto found = positions.find(key.column);
            if (found == positions.end())
                return fail(ErrorCode::unsupported, "this query cannot be sorted");
            key.column = found->second;
        }
        return {};
    }
    Result<void> done;
    for_each_expression(plan, [&](Expression& expression) {
        if (done)
            done = place(expression, positions);
    });
    return done;
}

} // namespace quarry::bind

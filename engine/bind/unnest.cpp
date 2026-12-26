#include "engine/bind/unnest.hpp"

#include "engine/bind/scope.hpp"

#include <algorithm>
#include <format>
#include <string_view>
#include <utility>

namespace quarry::bind {

namespace {

constexpr Type boolean{TypeId::boolean};

std::unexpected<Error> refuse(std::string_view reason, SourceRange where) {
    return fail(ErrorCode::unsupported,
                std::format("this subquery uses a column of the query around it {}", reason),
                "only conditions of WHERE can use such columns there, and below GROUP BY, "
                "DISTINCT or an aggregate function only comparisons with =",
                where);
}

/// The first column of the query around, if there is one.
std::optional<SourceRange> find_outer(const Expression& expression, std::size_t first) {
    std::optional<SourceRange> place;
    for_each_column(expression, [&](const Expression& column) {
        if (!place && column.index < first)
            place = column.where;
    });
    return place;
}
std::optional<SourceRange> find_outer(const Plan& plan, std::size_t first) {
    std::optional<SourceRange> place;
    for_each_expression(plan, [&](const Expression& expression) {
        if (!place)
            place = find_outer(expression, first);
    });
    for (const PlanPtr& input : plan.inputs) {
        if (!place)
            place = find_outer(*input, first);
    }
    return place;
}

bool has_inner(const Expression& expression, std::size_t first) {
    bool found = false;
    for_each_column(expression, [&](const Expression& column) { found = found || column.index >= first; });
    return found;
}

Expression when(std::vector<Expression> conditions, Expression value) {
    const SourceRange where = value.where;
    const Type type = value.type;
    // Nested and not one AND, so that a condition is computed only if those before it are true.
    for (; !conditions.empty(); conditions.pop_back()) {
        std::vector<Expression> arguments;
        arguments.push_back(std::move(conditions.back()));
        arguments.push_back(std::move(value));
        arguments.push_back(make_constant(Vector::null(type), where));
        value = make(Operation::choose, type, where, std::move(arguments));
    }
    return value;
}

struct Pulled {
    PlanPtr plan;
    std::vector<Expression> conditions;
};

class Unnester {
  public:
    Unnester(std::size_t first, ColumnIds& ids) : first_(first), ids_(ids) {}

    /// Takes the conditions with columns from outside out of the plan.
    Result<Pulled> pull(PlanPtr plan) {
        const auto place = find_outer(*plan, first_);
        if (!place)
            return Pulled{std::move(plan), {}};
        if (std::holds_alternative<Filter>(plan->node))
            return pull_filter(std::move(plan));
        if (std::holds_alternative<Project>(plan->node))
            return pull_project(std::move(plan));
        if (std::holds_alternative<Aggregate>(plan->node)) {
            if (std::get<Aggregate>(plan->node).groups.empty())
                return refuse("below an aggregate function of a table in FROM", *place);
            return pull_aggregate(std::move(plan));
        }
        // Without LIMIT the order means nothing.
        if (std::holds_alternative<Sort>(plan->node))
            return pull(std::move(plan->inputs[0]));
        if (std::holds_alternative<Join>(plan->node))
            return pull_join(std::move(plan));
        return refuse(std::holds_alternative<Limit>(plan->node) ? "below LIMIT" : "inside of UNION ALL",
                      *place);
    }

    /// The same for a query that always gives one row before HAVING, because it has
    /// aggregates and no groups. With correlated conditions, the plan has a row
    /// for each group that exists, and the values are right for those that do not.
    Result<Pulled> pull_single_group(PlanPtr plan, std::vector<Expression>& having) {
        if (std::holds_alternative<Aggregate>(plan->node)) {
            QUARRY_TRY(result, pull_aggregate(std::move(plan)));
            if (result.conditions.empty())
                return result;
            for (const AggregateCall& call : std::get<Aggregate>(result.plan->node).calls) {
                if (call.function != AggregateFunction::count &&
                    call.function != AggregateFunction::count_rows) {
                    continue; // the others are NULL without a row, as the join makes them
                }
                std::vector<Expression> arguments;
                arguments.push_back(make_column(call.id, call.type, call.where));
                arguments.push_back(make_constant(Vector::constant(call.type, std::int64_t{0}), call.where));
                replaced_.emplace(call.id,
                                  make(Operation::coalesce, call.type, call.where, std::move(arguments)));
            }
            return result;
        }
        QUARRY_TRY(result, pull_single_group(std::move(plan->inputs[0]), having));
        if (auto* filter = std::get_if<Filter>(&plan->node)) {
            for (Expression& condition : filter->conditions) {
                QUARRY_CHECK(replace(condition));
                having.push_back(std::move(condition));
            }
        } else if (auto* project = std::get_if<Project>(&plan->node)) {
            for (std::size_t index = 0; index < project->expressions.size(); ++index) {
                Expression& expression = project->expressions[index];
                const std::size_t id = plan->columns[index].id;
                QUARRY_CHECK(replace(expression));
                if (expression.operation != Operation::column || expression.index != id)
                    replaced_.emplace(id, std::move(expression));
            }
        }
        return result;
    }

    /// Puts in what belongs in the place of columns that are no longer in the plan.
    Result<void> replace(Expression& expression) const { return replace_columns(expression, replaced_); }

    [[nodiscard]] std::optional<SourceRange> outer(const Expression& expression) const {
        return find_outer(expression, first_);
    }

  private:
    Result<Pulled> pull_filter(PlanPtr plan) {
        QUARRY_TRY(result, pull(std::move(plan->inputs[0])));
        std::vector<Expression> kept;
        for (Expression& condition : std::get<Filter>(plan->node).conditions) {
            QUARRY_CHECK(replace(condition));
            (outer(condition) ? result.conditions : kept).push_back(std::move(condition));
        }
        result.plan = make_filter(std::move(result.plan), std::move(kept));
        return result;
    }

    Result<Pulled> pull_project(PlanPtr plan) {
        QUARRY_TRY(result, pull(std::move(plan->inputs[0])));
        Project project;
        std::vector<PlanColumn> columns;
        const auto keep = [&](const Expression& expression) {
            for_each_column(expression, [&](const Expression& column) {
                if (has_column(columns, column.index))
                    return;
                const auto found = std::ranges::find(result.plan->columns, column.index, &PlanColumn::id);
                if (found == result.plan->columns.end())
                    return;
                project.expressions.push_back(make_column(*found, column.where));
                columns.push_back(*found);
            });
        };
        std::vector<Expression> later;
        for (std::size_t index = 0; index < plan->columns.size(); ++index) {
            Expression& expression = std::get<Project>(plan->node).expressions[index];
            QUARRY_CHECK(replace(expression));
            if (outer(expression)) {
                later.push_back(expression);
                replaced_.emplace(plan->columns[index].id, std::move(expression));
                continue;
            }
            project.expressions.push_back(std::move(expression));
            columns.push_back(std::move(plan->columns[index]));
        }
        // The conditions above need their columns, and so do the expressions that are computed there.
        std::ranges::for_each(result.conditions, keep);
        std::ranges::for_each(later, keep);
        result.plan = make_plan(std::move(project), std::move(result.plan), std::move(columns));
        return result;
    }

    Result<Pulled> pull_aggregate(PlanPtr plan) {
        QUARRY_TRY(result, pull(std::move(plan->inputs[0])));
        auto& aggregate = std::get<Aggregate>(plan->node);
        std::optional<SourceRange> wrong;
        Result<void> replaced;
        for_each_expression(*plan, [&](Expression& expression) {
            if (replaced)
                replaced = replace(expression);
            if (!wrong)
                wrong = outer(expression);
        });
        QUARRY_CHECK(std::move(replaced));
        if (wrong)
            return refuse("in GROUP BY or in an aggregate function", *wrong);

        // The groups come before the aggregates in the columns.
        const auto calls = static_cast<std::ptrdiff_t>(aggregate.groups.size());
        std::vector<PlanColumn> keys(plan->columns.begin(), plan->columns.begin() + calls);
        for (Expression& condition : result.conditions) {
            const auto place = outer(condition);
            if (!place || !has_inner(condition, first_))
                continue; // it is the same for all rows, so the whole group is there or not
            const bool equal = condition.operation == Operation::equal;
            const bool left =
                equal && !outer(condition.arguments[0]) && !has_inner(condition.arguments[1], first_);
            const bool right =
                equal && !outer(condition.arguments[1]) && !has_inner(condition.arguments[0], first_);
            if (!left && !right)
                return refuse("in a condition below GROUP BY, DISTINCT or an aggregate function "
                              "that is not a single =",
                              *place);
            Expression& side = condition.arguments[left ? 0 : 1];
            const auto known = std::ranges::find_if(
                aggregate.groups, [&](const Expression& group) { return group.same(side); });
            if (known != aggregate.groups.end()) {
                side =
                    make_column(keys[static_cast<std::size_t>(known - aggregate.groups.begin())], side.where);
                continue;
            }
            const bool plain = side.operation == Operation::column;
            const PlanColumn key{plain ? side.index : ids_.take(), "", side.type};
            const SourceRange where = side.where;
            aggregate.groups.push_back(std::move(side));
            side = make_column(key, where);
            keys.push_back(key);
        }
        keys.insert(keys.end(), plan->columns.begin() + calls, plan->columns.end());
        plan->columns = std::move(keys);
        plan->inputs[0] = std::move(result.plan);
        result.plan = std::move(plan);
        return result;
    }

    Result<Pulled> pull_join(PlanPtr plan) {
        auto& join = std::get<Join>(plan->node);
        const bool inner = join.kind == JoinKind::inner;
        if (!inner) {
            const auto wrong = find_outer(join.kind == JoinKind::full ? *plan : *plan->inputs[1], first_);
            if (wrong)
                return refuse("on a side of an outer join or in a subquery inside of it", *wrong);
        }
        QUARRY_TRY(result, pull(std::move(plan->inputs[0])));
        QUARRY_TRY(right, pull(std::move(plan->inputs[1])));
        plan->inputs[0] = std::move(result.plan);
        plan->inputs[1] = std::move(right.plan);
        std::ranges::move(right.conditions, std::back_inserter(result.conditions));
        std::vector<Expression> kept;
        for (Expression& condition : join.conditions) {
            QUARRY_CHECK(replace(condition));
            const auto place = outer(condition);
            if (place && !inner)
                return refuse("in a condition of an outer join or of a subquery inside of it", *place);
            (place ? result.conditions : kept).push_back(std::move(condition));
        }
        join.conditions = std::move(kept);
        if (join.member) {
            QUARRY_CHECK(replace(*join.member));
            if (const auto place = outer(*join.member))
                return refuse("in the comparison of an IN inside of it", *place);
        }
        update_columns(*plan);
        result.plan = std::move(plan);
        return result;
    }

    std::size_t first_;
    ColumnIds& ids_;
    /// What stands for columns that are computed after the join and not in the plan.
    Replacements replaced_;
};

/// The aggregation without groups that makes the only row of the plan, if there is one.
bool has_single_group(const Plan& plan) {
    const Plan* step = &plan;
    while (std::holds_alternative<Project>(step->node) || std::holds_alternative<Filter>(step->node) ||
           std::holds_alternative<Sort>(step->node)) {
        step = step->inputs[0].get();
    }
    const auto* aggregate = std::get_if<Aggregate>(&step->node);
    return aggregate != nullptr && aggregate->groups.empty();
}

/// A plan with one row at most, the conditions for it, and the value of a column.
Result<UnnestedMembers> unnest_single_group(PlanPtr plan, std::size_t first, ColumnIds& ids) {
    Unnester unnester(first, ids);
    Expression value = make_column(plan->columns[0]);
    std::vector<Expression> having;
    QUARRY_TRY(pulled, unnester.pull_single_group(std::move(plan), having));
    QUARRY_CHECK(unnester.replace(value));
    UnnestedMembers result{
        {std::move(pulled.plan), JoinKind::single, std::move(pulled.conditions), std::move(value)}, {}};
    if (having.empty())
        return result;
    const Expression yes = make_constant(Vector::constant(boolean, std::uint8_t{1}), having[0].where);
    std::vector<Expression> arguments;
    arguments.push_back(when(having, yes));
    arguments.push_back(make_constant(Vector::constant(boolean, std::uint8_t{0}), yes.where));
    result.exists = make(Operation::coalesce, boolean, yes.where, std::move(arguments));
    result.query.value = when(std::move(having), std::move(result.query.value));
    return result;
}

} // namespace

Result<Unnested> unnest_scalar(PlanPtr plan, std::size_t first, ColumnIds& ids) {
    if (find_outer(*plan, first) && has_single_group(*plan)) {
        QUARRY_TRY(result, unnest_single_group(std::move(plan), first, ids));
        return std::move(result.query);
    }
    Unnester unnester(first, ids);
    Expression value = make_column(plan->columns[0]);
    QUARRY_TRY(pulled, unnester.pull(std::move(plan)));
    QUARRY_CHECK(unnester.replace(value));
    if (unnester.outer(value)) {
        // The value is computed after the join. Without a partner it is NULL.
        Project project;
        for (const PlanColumn& column : pulled.plan->columns)
            project.expressions.push_back(make_column(column));
        auto columns = pulled.plan->columns;
        const PlanColumn found{ids.take(), "found", boolean};
        project.expressions.push_back(make_constant(Vector::constant(boolean, std::uint8_t{1}), value.where));
        columns.push_back(found);
        pulled.plan = make_plan(std::move(project), std::move(pulled.plan), std::move(columns));
        std::vector<Expression> conditions;
        conditions.push_back(make_column(found, value.where));
        value = when(std::move(conditions), std::move(value));
    }
    return Unnested{std::move(pulled.plan), JoinKind::single, std::move(pulled.conditions), std::move(value)};
}

Result<Unnested> unnest_exists(PlanPtr plan, std::size_t first, ColumnIds& ids) {
    // What is selected, grouped or sorted does not change whether there is a row.
    while (true) {
        const auto* limit = std::get_if<Limit>(&plan->node);
        const auto* aggregate = std::get_if<Aggregate>(&plan->node);
        const bool useless = std::holds_alternative<Project>(plan->node) ||
                             std::holds_alternative<Sort>(plan->node) ||
                             (limit != nullptr && limit->offset == 0 && limit->count != 0U) ||
                             (aggregate != nullptr && !aggregate->groups.empty());
        if (!useless)
            break;
        plan = std::move(plan->inputs[0]);
    }
    if (find_outer(*plan, first) && has_single_group(*plan)) {
        // Any column will do; it is not used.
        PlanColumn column{ids.take(), "", boolean};
        Project project;
        project.expressions.push_back(make_constant(Vector::constant(boolean, std::uint8_t{1}), {}));
        std::vector<PlanColumn> columns;
        columns.push_back(std::move(column));
        plan = make_plan(std::move(project), std::move(plan), std::move(columns));
        QUARRY_TRY(result, unnest_single_group(std::move(plan), first, ids));
        if (result.exists)
            result.query.value = std::move(*result.exists);
        return std::move(result.query);
    }
    QUARRY_TRY(pulled, Unnester(first, ids).pull(std::move(plan)));
    return Unnested{std::move(pulled.plan), JoinKind::mark, std::move(pulled.conditions), {}};
}

Result<UnnestedMembers> unnest_members(PlanPtr plan, std::size_t first, ColumnIds& ids) {
    if (find_outer(*plan, first) && has_single_group(*plan))
        return unnest_single_group(std::move(plan), first, ids);
    Unnester unnester(first, ids);
    Expression value = make_column(plan->columns[0]);
    QUARRY_TRY(pulled, unnester.pull(std::move(plan)));
    QUARRY_CHECK(unnester.replace(value));
    return UnnestedMembers{
        {std::move(pulled.plan), JoinKind::mark, std::move(pulled.conditions), std::move(value)}, {}};
}

} // namespace quarry::bind

#include "engine/opt/rewrite.hpp"

#include "engine/opt/failure.hpp"

#include <algorithm>
#include <iterator>
#include <limits>
#include <set>
#include <utility>

namespace quarry::opt {

namespace {

using namespace bind;

constexpr Type boolean{TypeId::boolean};

/// Appends the parts of `a op b op c`.
void split(Expression expression, Operation operation, std::vector<Expression>& parts) {
    if (expression.operation != operation) {
        parts.push_back(std::move(expression));
        return;
    }
    for (Expression& argument : expression.arguments)
        split(std::move(argument), operation, parts);
}

Expression combine(std::vector<Expression> parts, Operation operation) {
    Expression result = std::move(parts[0]);
    for (std::size_t index = 1; index < parts.size(); ++index) {
        Expression next;
        next.operation = operation;
        next.type = boolean;
        next.where = {result.where.begin, parts[index].where.end};
        next.arguments.push_back(std::move(result));
        next.arguments.push_back(std::move(parts[index]));
        result = std::move(next);
    }
    return result;
}

/// (a AND b) OR (a AND c) becomes a AND (b OR c). That is also right if a is null.
void add_common(Expression condition, std::vector<Expression>& result) {
    if (condition.operation != Operation::logical_or) {
        result.push_back(std::move(condition));
        return;
    }
    std::vector<Expression> branches;
    split(condition, Operation::logical_or, branches);
    std::vector<std::vector<Expression>> parts(branches.size());
    for (std::size_t index = 0; index < branches.size(); ++index)
        split(std::move(branches[index]), Operation::logical_and, parts[index]);
    std::vector<Expression> common;
    for (const Expression& candidate : parts[0]) {
        const auto is_same = [&](const Expression& other) { return other.same(candidate); };
        const bool everywhere = std::ranges::all_of(parts, [&](const std::vector<Expression>& branch) {
            return std::ranges::any_of(branch, is_same);
        });
        if (everywhere && !can_fail(candidate) && std::ranges::none_of(common, is_same))
            common.push_back(candidate);
    }
    if (common.empty()) {
        result.push_back(std::move(condition));
        return;
    }
    std::vector<Expression> rest;
    bool any_empty = false;
    for (std::vector<Expression>& branch : parts) {
        std::erase_if(branch, [&](const Expression& part) {
            return std::ranges::any_of(common, [&](const Expression& other) { return other.same(part); });
        });
        any_empty = any_empty || branch.empty();
        if (!branch.empty())
            rest.push_back(combine(std::move(branch), Operation::logical_and));
    }
    std::ranges::move(common, std::back_inserter(result));
    // A branch that has nothing else is true whenever the common part is.
    if (!any_empty)
        result.push_back(combine(std::move(rest), Operation::logical_or));
}

std::vector<Expression> split_all(std::vector<Expression> conditions, bool common) {
    std::vector<Expression> parts;
    for (Expression& condition : conditions)
        split(std::move(condition), Operation::logical_and, parts);
    if (!common)
        return parts;
    std::vector<Expression> result;
    for (Expression& part : parts)
        add_common(std::move(part), result);
    parts.clear();
    for (Expression& part : result)
        split(std::move(part), Operation::logical_and, parts);
    return parts;
}

std::set<std::size_t> ids_of(const Plan& plan) {
    std::set<std::size_t> ids;
    for (const PlanColumn& column : plan.columns)
        ids.insert(column.id);
    return ids;
}

/// Which sides of a join an expression uses.
struct Sides {
    bool left = false;
    bool right = false;
};
Sides sides_of(const Expression& expression, const std::set<std::size_t>& right) {
    Sides sides;
    for_each_column(expression, [&](const Expression& column) {
        (right.contains(column.index) ? sides.right : sides.left) = true;
    });
    return sides;
}

bool is_small(const Expression& expression, std::size_t& left) {
    if (left-- == 0)
        return false;
    return std::ranges::all_of(expression.arguments,
                               [&](const Expression& argument) { return is_small(argument, left); });
}

class Mover {
  public:
    explicit Mover(bool common) : common_(common) {}

    /// Puts conditions on the rows of `plan` as far down in it as possible. None of them can fail.
    // NOLINTNEXTLINE(misc-no-recursion)
    Result<PlanPtr> move(PlanPtr plan, std::vector<Expression> conditions) {
        if (auto* filter = std::get_if<Filter>(&plan->node))
            return move_filter(std::move(plan->inputs[0]), std::move(filter->conditions),
                               std::move(conditions));
        if (std::holds_alternative<Project>(plan->node))
            return move_project(std::move(plan), std::move(conditions));
        if (std::holds_alternative<Aggregate>(plan->node))
            return move_aggregate(std::move(plan), std::move(conditions));
        if (std::holds_alternative<UnionAll>(plan->node))
            return move_union(std::move(plan), conditions);
        if (std::holds_alternative<Join>(plan->node))
            return move_join(std::move(plan), std::move(conditions));
        if (std::holds_alternative<Sort>(plan->node)) {
            QUARRY_ASSIGN(plan->inputs[0], move(std::move(plan->inputs[0]), std::move(conditions)));
            return plan;
        }
        for (PlanPtr& input : plan->inputs)
            QUARRY_ASSIGN(input, move(std::move(input), {}));
        return make_filter(std::move(plan), std::move(conditions));
    }

  private:
    Result<PlanPtr> move_filter(PlanPtr input, std::vector<Expression> own, std::vector<Expression> movable) {
        std::vector<Expression> stay;
        std::vector<Expression> all;
        for (Expression& condition : split_all(std::move(own), common_))
            (can_fail(condition) ? stay : all).push_back(std::move(condition));
        std::ranges::move(movable, std::back_inserter(all));
        QUARRY_TRY(plan, move(std::move(input), std::move(all)));
        return make_filter(std::move(plan), std::move(stay));
    }

    /// Splits conditions into those that are still small and cannot fail with
    /// `replacements` put in, and the others. One that would get too large stays
    /// where it is: that is a reason not to move it, and no error of the query.
    static void replace(std::vector<Expression>& conditions, const Replacements& replacements,
                        std::vector<Expression>& below) {
        std::vector<Expression> above;
        for (Expression& condition : conditions) {
            Expression other = condition;
            QUARRY_CHECK(replace_columns(other, replacements));
            std::size_t left = 100;
            const bool good = is_small(other, left) && !can_fail(other);
            (good ? below : above).push_back(good ? std::move(other) : std::move(condition));
        }
        conditions = std::move(above);
    }

    Result<PlanPtr> move_project(PlanPtr plan, std::vector<Expression> conditions) {
        const auto& expressions = std::get<Project>(plan->node).expressions;
        Replacements replacements;
        for (std::size_t index = 0; index < expressions.size(); ++index)
            replacements.emplace(plan->columns[index].id, expressions[index]);
        std::vector<Expression> below;
        replace(conditions, replacements, below);
        QUARRY_ASSIGN(plan->inputs[0], move(std::move(plan->inputs[0]), std::move(below)));
        return make_filter(std::move(plan), std::move(conditions));
    }

    Result<PlanPtr> move_aggregate(PlanPtr plan, std::vector<Expression> conditions) {
        const auto& groups = std::get<Aggregate>(plan->node).groups;
        Replacements replacements;
        for (std::size_t index = 0; index < groups.size(); ++index) {
            // Both zeros are one group, but a condition can tell them apart.
            if (!groups[index].type.is(TypeId::real))
                replacements.emplace(plan->columns[index].id, groups[index]);
        }
        std::vector<Expression> movable;
        std::vector<Expression> stay;
        for (Expression& condition : conditions) {
            bool only_groups = !groups.empty();
            for_each_column(condition, [&](const Expression& column) {
                only_groups = only_groups && replacements.contains(column.index);
            });
            (only_groups ? movable : stay).push_back(std::move(condition));
        }
        std::vector<Expression> below;
        replace(movable, replacements, below);
        std::ranges::move(movable, std::back_inserter(stay));
        QUARRY_ASSIGN(plan->inputs[0], move(std::move(plan->inputs[0]), std::move(below)));
        return make_filter(std::move(plan), std::move(stay));
    }

    Result<PlanPtr> move_union(PlanPtr plan, const std::vector<Expression>& conditions) {
        for (PlanPtr& input : plan->inputs) {
            Replacements replacements;
            for (std::size_t index = 0; index < plan->columns.size(); ++index)
                replacements.emplace(plan->columns[index].id, make_column(input->columns[index]));
            std::vector<Expression> own = conditions;
            for (Expression& condition : own)
                QUARRY_CHECK(replace_columns(condition, replacements));
            QUARRY_ASSIGN(input, move(std::move(input), std::move(own)));
        }
        return plan;
    }

    Result<PlanPtr> move_join(PlanPtr plan, std::vector<Expression> conditions) {
        auto& join = std::get<Join>(plan->node);
        const std::set<std::size_t> right_ids = ids_of(*plan->inputs[1]);
        const bool inner = join.kind == JoinKind::inner;
        const bool full = join.kind == JoinKind::full;
        const bool semi = join.kind == JoinKind::semi;
        std::vector<Expression> left;
        std::vector<Expression> right;
        std::vector<Expression> above;
        std::vector<Expression> own;
        // Conditions on the result of the join.
        for (Expression& condition : conditions) {
            const Sides sides = sides_of(condition, right_ids);
            // The mark is no column of the left side either.
            bool mark = false;
            for_each_column(condition, [&](const Expression& column) {
                mark = mark || (join.kind == JoinKind::mark && column.index == plan->columns.back().id);
            });
            if (full || mark || (sides.right && !inner)) {
                above.push_back(std::move(condition));
            } else {
                (!sides.right ? left : !sides.left ? right : own).push_back(std::move(condition));
            }
        }
        // Conditions of the join itself. Those that cannot fail go first.
        std::vector<Expression> last;
        bool first = true;
        for (Expression& condition : split_all(std::move(join.conditions), common_)) {
            const Sides sides = sides_of(condition, right_ids);
            // The first one is computed for all pairs, so it may fail as a key too.
            const bool safe = !can_fail(condition);
            if (safe && !full && sides.right && !sides.left) {
                right.push_back(std::move(condition));
            } else if (safe && (inner || semi) && !sides.right) {
                left.push_back(std::move(condition));
            } else if (safe || first) {
                own.push_back(std::move(condition));
            } else {
                last.push_back(std::move(condition));
            }
            first = false;
        }
        std::ranges::move(last, std::back_inserter(own));
        join.conditions.clear();
        for (Expression& condition : own) {
            if (!make_key(join, condition, right_ids))
                join.conditions.push_back(std::move(condition));
        }
        QUARRY_ASSIGN(plan->inputs[0], move(std::move(plan->inputs[0]), std::move(left)));
        QUARRY_ASSIGN(plan->inputs[1], move(std::move(plan->inputs[1]), std::move(right)));
        return make_filter(std::move(plan), std::move(above));
    }

    static bool make_key(Join& join, Expression& condition, const std::set<std::size_t>& right_ids) {
        if (condition.operation != Operation::equal)
            return false;
        const Sides first = sides_of(condition.arguments[0], right_ids);
        const Sides second = sides_of(condition.arguments[1], right_ids);
        const bool straight = first.left && !first.right && second.right && !second.left;
        const bool crossed = first.right && !first.left && second.left && !second.right;
        if (!straight && !crossed)
            return false;
        // One that can fail and was not the first has to wait for the others. All keys
        // are computed before the first look into the hash table.
        if (can_fail(condition) && !(join.keys.empty() && join.conditions.empty()))
            return false;
        join.keys.push_back({std::move(condition.arguments[straight ? 0 : 1]),
                             std::move(condition.arguments[straight ? 1 : 0])});
        return true;
    }

    bool common_;
};

class Pruner {
  public:
    using Ids = std::set<std::size_t>;

    /// Keeps the needed columns, and perhaps some more.
    // NOLINTNEXTLINE(misc-no-recursion)
    void prune(Plan& plan, Ids needed) {
        if (auto* scan = std::get_if<Scan>(&plan.node)) {
            std::vector<std::size_t> columns;
            std::vector<PlanColumn> kept;
            for (std::size_t index = 0; index < plan.columns.size(); ++index) {
                if (!needed.contains(plan.columns[index].id))
                    continue;
                columns.push_back(scan->columns[index]);
                kept.push_back(std::move(plan.columns[index]));
            }
            scan->columns = std::move(columns);
            plan.columns = std::move(kept);
            return;
        }
        if (auto* project = std::get_if<Project>(&plan.node)) {
            std::vector<Expression> expressions;
            std::vector<PlanColumn> kept;
            for (std::size_t index = 0; index < plan.columns.size(); ++index) {
                // An error in a column is an error of the query, whoever uses the column.
                if (!needed.contains(plan.columns[index].id) && !can_fail(project->expressions[index]))
                    continue;
                expressions.push_back(std::move(project->expressions[index]));
                kept.push_back(std::move(plan.columns[index]));
            }
            project->expressions = std::move(expressions);
            plan.columns = std::move(kept);
            needed.clear();
        }
        if (std::holds_alternative<Aggregate>(plan.node))
            needed.clear();
        if (std::holds_alternative<UnionAll>(plan.node)) {
            // The columns belong together by their position, so all of them stay.
            for (const PlanPtr& input : plan.inputs)
                keep_only(*input, ids_of(*input));
            return;
        }
        if (const auto* sort = std::get_if<Sort>(&plan.node)) {
            for (const SortKey& key : sort->keys)
                needed.insert(key.column);
        }
        const Ids above = needed;
        for_each_expression(plan, [&](const Expression& expression) {
            for_each_column(expression, [&](const Expression& column) { needed.insert(column.index); });
        });
        if (!std::holds_alternative<Join>(plan.node)) {
            for (const PlanPtr& input : plan.inputs)
                prune(*input, needed);
            update_columns(plan);
            return;
        }
        prune(*plan.inputs[0], needed);
        const Ids right = ids_of(*plan.inputs[1]);
        Ids used;
        std::ranges::set_intersection(needed, right, std::inserter(used, used.end()));
        prune(*plan.inputs[1], used);
        plan.inputs[1] = only(std::move(plan.inputs[1]), used);
        // The mark is the last column and stays there.
        const bool mark = std::get<Join>(plan.node).kind == JoinKind::mark;
        std::vector<PlanColumn> kept;
        update_columns(plan);
        for (std::size_t index = 0; index < plan.columns.size(); ++index) {
            const bool last = mark && index + 1 == plan.columns.size();
            if (last || above.contains(plan.columns[index].id))
                kept.push_back(std::move(plan.columns[index]));
        }
        plan.columns = std::move(kept);
    }

  private:
    void keep_only(Plan& plan, const Ids& ids) { prune(plan, ids); }

    /// The side of a join that is kept in memory should have nothing that nobody uses.
    static PlanPtr only(PlanPtr plan, const Ids& ids) {
        if (std::ranges::all_of(plan->columns,
                                [&](const PlanColumn& column) { return ids.contains(column.id); }))
            return plan;
        Project project;
        std::vector<PlanColumn> columns;
        for (const PlanColumn& column : plan->columns) {
            if (ids.contains(column.id)) {
                project.expressions.push_back(make_column(column));
                columns.push_back(column);
            }
        }
        return make_plan(std::move(project), std::move(plan), std::move(columns));
    }
};

/// `most` is how many rows the step above looks at.
// NOLINTNEXTLINE(misc-no-recursion)
void limit_sorts(Plan& plan, std::optional<std::uint64_t> most) {
    if (const auto* limit = std::get_if<Limit>(&plan.node)) {
        const std::uint64_t all = std::numeric_limits<std::uint64_t>::max();
        most.reset();
        if (limit->count)
            most = *limit->count > all - limit->offset ? all : *limit->count + limit->offset;
    } else if (auto* sort = std::get_if<Sort>(&plan.node)) {
        sort->most = most;
        most.reset();
    } else if (!std::holds_alternative<Project>(plan.node)) {
        most.reset();
    }
    for (const PlanPtr& input : plan.inputs)
        limit_sorts(*input, most);
}

} // namespace

Result<PlanPtr> rewrite(PlanPtr plan, const Rules& rules) {
    if (rules.move_conditions)
        QUARRY_ASSIGN(plan, Mover(rules.common_conditions).move(std::move(plan), {}));
    if (rules.prune_columns)
        Pruner().prune(*plan, ids_of(*plan));
    if (rules.top_rows)
        limit_sorts(*plan, std::nullopt);
    return plan;
}

} // namespace quarry::opt

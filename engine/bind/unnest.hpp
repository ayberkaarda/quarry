#pragma once

#include "engine/bind/plan.hpp"

#include <vector>

/// Turns subqueries into the right side of a join. A subquery is correlated if it
/// uses columns of the query around it. Those are the ones with a number below
/// `first`, because the columns of the subquery got their numbers later.
///
/// Conditions with such columns move up until they are conditions of the join. On
/// the way they may pass an aggregation only if they compare for equality: then
/// the side of the subquery becomes one more group. What cannot be moved is an
/// error of the kind `unsupported`.
namespace quarry::bind {

struct Unnested {
    PlanPtr plan;
    JoinKind kind = JoinKind::single;
    std::vector<Expression> conditions; // over the columns around and those of `plan`
    Expression value;                   // the same; not for EXISTS
};

/// A subquery with one column whose value is wanted: one row, or NULL if there is none.
[[nodiscard]] Result<Unnested> unnest_scalar(PlanPtr plan, std::size_t first, ColumnIds& ids);

/// For EXISTS. Most of them only need a mark, which is the kind of the result.
/// Otherwise `value` is the answer.
[[nodiscard]] Result<Unnested> unnest_exists(PlanPtr plan, std::size_t first, ColumnIds& ids);

/// For x IN (query): `value` has to be compared with x. The kind is `mark` if
/// there can be many rows. If it is `single` there is at most one, and `exists` of
/// it says whether, unless there is always one.
struct UnnestedMembers {
    Unnested query;
    std::optional<Expression> exists;
};
[[nodiscard]] Result<UnnestedMembers> unnest_members(PlanPtr plan, std::size_t first, ColumnIds& ids);

} // namespace quarry::bind

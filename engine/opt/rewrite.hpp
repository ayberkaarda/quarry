#pragma once

#include "engine/bind/plan.hpp"

/// Rules that make a plan faster and never change its rows. Joins stay in the
/// order in which the query has them.
///
/// Conditions only move to a place where more rows are seen if they cannot fail.
/// So a rule never causes an error that the query as it is written does not have.
namespace quarry::opt {

/// Each rule can be switched off. Tests run without each of them.
struct Rules {
    /// Moves conditions as far down as possible, and makes keys of the join from
    /// comparisons between its sides. Without it, a FROM with commas makes all pairs.
    bool move_conditions = true;
    /// Takes conditions that all parts of an OR have in front of it.
    bool common_conditions = true;
    /// Drops columns that nobody uses.
    bool prune_columns = true;
    /// Tells a sort how many rows a LIMIT above it needs.
    bool top_rows = true;
};

[[nodiscard]] Result<bind::PlanPtr> rewrite(bind::PlanPtr plan, const Rules& rules = {});

} // namespace quarry::opt

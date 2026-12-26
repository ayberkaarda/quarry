#pragma once

#include "engine/bind/plan.hpp"
#include "engine/opt/estimate.hpp"

#include <vector>

/// The rules that need no statistics. Each makes a plan faster and never changes its rows.
///
/// Conditions only move to a place where more rows are seen if they cannot fail.
/// So a rule never causes an error that the query as it is written does not have.
namespace quarry::opt {

/// Computes parts of expressions that are the same for every row. A part that fails stays
/// as it is, because perhaps no row needs it.
void fold_constants(bind::Plan& plan, const Evaluate& evaluate);

/// Takes conditions that all parts of an OR have in front of it.
void split_common_conditions(bind::Plan& plan);

/// Moves conditions as far down as possible, and makes keys of the join from
/// comparisons between its sides. Without it, a FROM with commas makes all pairs.
[[nodiscard]] Result<bind::PlanPtr> move_conditions(bind::PlanPtr plan);

/// Drops columns that nobody uses. `needed` are the ones that the result has to have.
void prune_columns(bind::Plan& plan, const std::vector<bind::PlanColumn>& needed);

/// Tells a sort how many rows a LIMIT above it needs.
void limit_sorts(bind::Plan& plan);

} // namespace quarry::opt

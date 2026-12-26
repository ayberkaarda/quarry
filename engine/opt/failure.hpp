#pragma once

#include "engine/bind/plan.hpp"

namespace quarry::opt {

/// Whether computing the expression could end in an error for some row. False is a
/// promise, true is only a possibility. An expression that cannot fail may be
/// computed for rows that the query as it is written would never have looked at.
[[nodiscard]] bool can_fail(const bind::Expression& expression);

/// Whether the function could give a sum that is too large, for some set of rows. Their
/// order never matters.
[[nodiscard]] bool sum_can_fail(const bind::AggregateCall& call);

} // namespace quarry::opt

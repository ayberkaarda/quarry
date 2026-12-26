#pragma once

#include "engine/bind/expression.hpp"

namespace quarry::opt {

/// Whether computing the expression could end in an error for some row. False is a
/// promise, true is only a possibility. An expression that cannot fail may be
/// computed for rows that the query as it is written would never have looked at.
[[nodiscard]] bool can_fail(const bind::Expression& expression);

} // namespace quarry::opt

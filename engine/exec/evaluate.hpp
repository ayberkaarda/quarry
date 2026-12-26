#pragma once

#include "engine/bind/expression.hpp"
#include "engine/common/vector.hpp"

namespace quarry::exec {

/// The value of an expression for the selected rows of a chunk. Rows that are
/// not selected are never looked at, so they cannot cause an error.
[[nodiscard]] Result<Vector> evaluate(const bind::Expression& expression, const DataChunk& chunk,
                                      const SelectionVector& selection);

/// The selected rows for which a condition is true, and neither false nor null.
/// The right side of AND only sees the rows that the left side leaves.
[[nodiscard]] Result<SelectionVector> select_rows(const bind::Expression& condition, const DataChunk& chunk,
                                                  const SelectionVector& selection);

} // namespace quarry::exec

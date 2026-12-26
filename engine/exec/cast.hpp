#pragma once

#include "engine/common/error.hpp"
#include "engine/common/vector.hpp"

namespace quarry::exec {

/// Turns the selected rows into values of another type. `chunk` gives the size.
[[nodiscard]] Result<Vector> cast_vector(const Vector& input, const Type& type, const DataChunk& chunk,
                                         const SelectionVector& selection, SourceRange where);
/// The same for a comparison: a number that is too large for a DECIMAL(38,x) becomes the
/// largest or the smallest number in memory, which is further from zero than all others.
[[nodiscard]] Result<Vector> cast_to_compare(const Vector& input, const Type& type, const DataChunk& chunk,
                                             const SelectionVector& selection);

} // namespace quarry::exec

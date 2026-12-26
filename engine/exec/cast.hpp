#pragma once

#include "engine/common/error.hpp"
#include "engine/common/vector.hpp"

namespace quarry::exec {

/// Turns the selected rows into values of another type. `chunk` gives the size.
[[nodiscard]] Result<Vector> cast_vector(const Vector& input, const Type& type, const DataChunk& chunk,
                                         const SelectionVector& selection, SourceRange where);

} // namespace quarry::exec

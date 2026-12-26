#pragma once

#include "engine/bind/expression.hpp"
#include "engine/common/vector.hpp"

#include <vector>

namespace quarry::exec {

/// Which values a condition can have for the rows of a row group. It may name a value
/// that no row has, but never leaves one out.
struct Outcomes {
    bool yes = true;
    bool no = true;
    bool unknown = true;
};

/// The zone maps of one row group, for the columns of a scan.
struct Zone {
    DataChunk smallest; // one row; null if there are only nulls
    DataChunk largest;
    std::vector<bool> has_null;
};

/// For a condition that cannot fail.
[[nodiscard]] Outcomes outcomes(const bind::Expression& condition, const Zone& zone);

} // namespace quarry::exec

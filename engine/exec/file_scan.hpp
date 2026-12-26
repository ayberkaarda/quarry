#pragma once

#include "engine/exec/execute.hpp"

#include <vector>

namespace quarry::exec {

/// Reads a table from its file and keeps the rows for which all conditions are true,
/// in the same way as a filter behind a scan. `plan` is the scan.
///
/// Conditions are looked at in their order. As long as none of them can fail, they
/// leave out row groups by their zone maps, and decide for each different value once
/// if a segment has codes. A condition that can fail sees the same rows as in a
/// filter: a row group is only left out because of conditions in front of it.
[[nodiscard]] Result<void> scan_file(const bind::Plan& plan, const std::vector<bind::Expression>& conditions,
                                     const ExecuteOptions& options, Sink& next);

} // namespace quarry::exec

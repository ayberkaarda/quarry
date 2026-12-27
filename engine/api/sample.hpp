#pragma once

#include "engine/common/error.hpp"
#include "engine/common/workers.hpp"
#include "engine/storage/catalogue.hpp"

#include <vector>

namespace quarry {

/// The tables that the studio opens: what invented radio stations have played in one year. They are the
/// same every time and on every system. The records of the last year are few among all tracks, but have
/// many of the plays, which no statistic of a single column can say.
[[nodiscard]] Result<std::vector<storage::TablePtr>> sample_tables(const WorkOptions& work = {});

} // namespace quarry

#pragma once

#include "engine/api/database.hpp"

namespace quarry {

/// How the columns of a table are stored, one row for each: its encodings and why the
/// writer took them, bytes as plain values and as stored, nulls, and the estimate of
/// different values. Fails for a table in memory.
[[nodiscard]] Result<QueryResult> storage_report(const storage::Table& table);

} // namespace quarry

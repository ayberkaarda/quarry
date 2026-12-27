#pragma once

#include "engine/common/column.hpp"
#include "engine/common/error.hpp"
#include "engine/common/types.hpp"
#include "engine/common/workers.hpp"
#include "engine/storage/statistics.hpp"

#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace quarry::storage {

struct StoredTable;

/// Rows in memory or in a file. A table never changes: adding rows makes a new
/// one, so a running query keeps what it has begun to read.
struct Table {
    std::string name;
    std::vector<ColumnInfo> columns;
    std::vector<std::shared_ptr<const Column>> data; // empty if the rows are in a file
    std::size_t rows = 0;
    std::shared_ptr<const StoredTable> stored; // null if the rows are in memory
    StatisticsPtr statistics;                  // null if nobody has collected them
};
using TablePtr = std::shared_ptr<const Table>;

/// About how much memory its rows have, without long texts.
[[nodiscard]] std::uint64_t rough_bytes(const Table& table);

/// Collects the statistics of a table in memory that has none yet.
[[nodiscard]] Result<void> collect_statistics(Table& table, const WorkOptions& work = {});

/// The table itself, or a copy in memory if its rows are in a file.
[[nodiscard]] Result<TablePtr> in_memory(const TablePtr& table, const WorkOptions& work = {});

/// The rows of `first` and then those of `second`, under the name of `first`, in memory.
[[nodiscard]] Result<TablePtr> append(const TablePtr& first, const Table& second,
                                      const WorkOptions& work = {});

/// The tables by name. The case of letters does not matter.
class Catalogue {
  public:
    /// Null if there is no such table.
    [[nodiscard]] TablePtr find(std::string_view name) const;
    void put(TablePtr table);
    bool remove(std::string_view name);
    /// Ordered by name.
    [[nodiscard]] std::vector<TablePtr> tables() const;

  private:
    std::map<std::string, TablePtr> tables_;
};

} // namespace quarry::storage

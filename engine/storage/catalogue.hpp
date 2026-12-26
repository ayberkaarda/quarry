#pragma once

#include "engine/common/column.hpp"
#include "engine/common/types.hpp"

#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace quarry::storage {

/// Rows in memory. A table never changes: adding rows makes a new one, so a
/// running query keeps what it has begun to read.
struct Table {
    std::string name;
    std::vector<ColumnInfo> columns;
    std::vector<std::shared_ptr<const Column>> data;
    std::size_t rows = 0;
};
using TablePtr = std::shared_ptr<const Table>;

/// The rows of `first` and then those of `second`, under the name of `first`.
[[nodiscard]] TablePtr append(const TablePtr& first, const Table& second);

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

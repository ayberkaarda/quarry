#pragma once

#include "engine/bind/plan.hpp"
#include "engine/sql/ast.hpp"
#include "engine/storage/catalogue.hpp"

#include <string_view>
#include <vector>

namespace quarry::bind {

/// How many expressions one list of a query may have.
inline constexpr std::size_t max_list = 4'096;

/// Finds the names and types of a query. `text` is what the query was read from;
/// a column without a name is called like its expression.
[[nodiscard]] Result<PlanPtr> bind_query(const sql::Query& query, std::string_view text,
                                         const storage::Catalogue& catalogue);

/// The columns of a CREATE TABLE without a query.
[[nodiscard]] Result<std::vector<ColumnInfo>> bind_columns(const std::vector<sql::ColumnDefinition>& columns);

/// The table with this name, or an error that suggests another one.
[[nodiscard]] Result<storage::TablePtr> find_table(const sql::Name& name,
                                                   const storage::Catalogue& catalogue);

} // namespace quarry::bind

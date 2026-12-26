#include "engine/storage/catalogue.hpp"

#include "engine/common/text.hpp"

#include <algorithm>
#include <utility>

namespace quarry::storage {

void collect_statistics(Table& table) {
    std::vector<Type> types;
    types.reserve(table.columns.size());
    for (const ColumnInfo& column : table.columns)
        types.push_back(column.type);
    StatisticsCollector collector(types);
    for (std::size_t begin = 0; begin < table.rows; begin += default_vector_size) {
        DataChunk chunk;
        chunk.size = std::min(default_vector_size, table.rows - begin);
        chunk.selection = SelectionVector::all(chunk.size);
        chunk.columns.reserve(table.data.size());
        for (const auto& column : table.data)
            chunk.columns.push_back(Column::slice(column, begin, chunk.size));
        collector.add(chunk);
    }
    table.statistics = collector.finish();
}

Result<TablePtr> in_memory(const TablePtr& table) { return table; }

Result<TablePtr> append(const TablePtr& first, const Table& second) {
    QUARRY_TRY_CONST(before, in_memory(first));
    auto result = std::make_shared<Table>(*before);
    result->rows += second.rows;
    for (std::size_t index = 0; index < result->data.size(); ++index) {
        if (before->rows == 0) {
            result->data[index] = second.data[index];
            continue;
        }
        auto column = std::make_shared<Column>(before->columns[index].type);
        for (const auto& part : {before->data[index], second.data[index]}) {
            column->append(Column::slice(part, 0, part->size()), SelectionVector::all(part->size()));
        }
        result->data[index] = std::move(column);
    }
    if (before->rows == 0 && second.statistics) {
        result->statistics = second.statistics;
    } else {
        collect_statistics(*result);
    }
    return result;
}

TablePtr Catalogue::find(std::string_view name) const {
    const auto found = tables_.find(lower_case(name));
    return found == tables_.end() ? nullptr : found->second;
}

void Catalogue::put(TablePtr table) {
    std::string key = lower_case(table->name);
    tables_.insert_or_assign(std::move(key), std::move(table));
}

bool Catalogue::remove(std::string_view name) { return tables_.erase(lower_case(name)) > 0; }

std::vector<TablePtr> Catalogue::tables() const {
    std::vector<TablePtr> result;
    result.reserve(tables_.size());
    for (const auto& [name, table] : tables_)
        result.push_back(table);
    return result;
}

} // namespace quarry::storage

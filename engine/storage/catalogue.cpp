#include "engine/storage/catalogue.hpp"

#include "engine/common/text.hpp"

#include <algorithm>
#include <utility>

namespace quarry::storage {

std::uint64_t rough_bytes(const Table& table) {
    return std::uint64_t{table.rows} * table.data.size() * sizeof(std::uint64_t);
}

Result<void> collect_statistics(Table& table, const WorkOptions& work) {
    std::vector<Type> types;
    types.reserve(table.columns.size());
    for (const ColumnInfo& column : table.columns)
        types.push_back(column.type);
    StatisticsCollector collector(types);
    const auto chunk_of = [&](std::size_t number) {
        DataChunk chunk;
        const std::size_t begin = number * default_vector_size;
        chunk.size = std::min(default_vector_size, table.rows - begin);
        chunk.selection = SelectionVector::all(chunk.size);
        chunk.columns.reserve(table.data.size());
        for (const auto& column : table.data)
            chunk.columns.push_back(Column::slice(column, begin, chunk.size));
        return chunk;
    };
    const std::size_t chunks = (table.rows + default_vector_size - 1) / default_vector_size;
    QUARRY_CHECK(collector.add(chunks, chunk_of, work));
    table.statistics = collector.finish();
    return {};
}

Result<TablePtr> append(const TablePtr& first, const Table& second, const WorkOptions& work) {
    QUARRY_TRY(before, in_memory(first, work));
    const DiscardAtEnd old(work.workers, before, rough_bytes(*before));
    auto result = std::make_shared<Table>(*before);
    result->rows += second.rows;
    DiscardAtEnd half_done(work.workers, result, rough_bytes(*result));
    if (before->rows == 0) {
        result->data = second.data;
        if (second.statistics) {
            result->statistics = second.statistics;
            half_done.keep();
            return result;
        }
    } else {
        QUARRY_CHECK(run_tasks(work.workers, result->data.size(), [&](std::size_t index) -> Result<void> {
            const auto column = std::make_shared<Column>(before->columns[index].type);
            result->data[index] = column;
            column->reserve(result->rows);
            for (const auto& part : {before->data[index], second.data[index]}) {
                for (std::size_t begin = 0; begin < part->size(); begin += default_vector_size) {
                    QUARRY_CHECK(work.check());
                    const std::size_t count = std::min(default_vector_size, part->size() - begin);
                    column->append(Column::slice(part, begin, count), SelectionVector::all(count));
                }
            }
            return {};
        }));
    }
    QUARRY_CHECK(collect_statistics(*result, work));
    half_done.keep();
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

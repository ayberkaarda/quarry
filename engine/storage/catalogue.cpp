#include "engine/storage/catalogue.hpp"

#include "engine/common/text.hpp"

#include <utility>

namespace quarry::storage {

TablePtr append(const TablePtr& first, const Table& second) {
    auto result = std::make_shared<Table>(*first);
    result->rows += second.rows;
    for (std::size_t index = 0; index < result->data.size(); ++index) {
        if (first->rows == 0) {
            result->data[index] = second.data[index];
            continue;
        }
        auto column = std::make_shared<Column>(first->columns[index].type);
        for (const auto& part : {first->data[index], second.data[index]}) {
            column->append(Column::slice(part, 0, part->size()), SelectionVector::all(part->size()));
        }
        result->data[index] = std::move(column);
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

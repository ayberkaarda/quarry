// Any text as a CSV file. The loader has to accept the types that it found
// itself, count every record, and only give out valid UTF-8.
#include "engine/storage/csv.hpp"
#include "engine/common/utf8.hpp"
#include "engine/storage/csv_reader.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string_view>

namespace {

void require(bool condition, const char* problem) {
    if (condition)
        return;
    std::fprintf(stderr, "%s\n", problem);
    std::abort();
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    using namespace quarry;
    if (size == 0)
        return 0;
    // The first byte chooses the options.
    storage::CsvOptions options;
    if ((data[0] & 1U) != 0)
        options.header = (data[0] & 2U) != 0;
    if ((data[0] & 4U) != 0)
        options.delimiter = ';';
    const std::string_view text(reinterpret_cast<const char*>(data + 1),
                                size - 1); // NOLINT(*-reinterpret-cast)
    const auto shape = storage::inspect_csv(text, options);
    if (!shape)
        return 0;
    const auto load = storage::load_csv(text, *shape, "t");
    // Cut into parts it has to give the same.
    static Workers workers(3);
    const auto parts = storage::load_csv(text, *shape, "t",
                                         {.work = {&workers, {}}, .part_bytes = 1 + (data[0] >> 3U) % 16U});
    require(parts.has_value() == load.has_value(), "parts change whether there is an error");
    if (!load) {
        require(parts.error() == load.error(), "parts change the error");
        return 0;
    }
    require(parts->lines == load->lines && parts->blank == load->blank &&
                parts->table->rows == load->table->rows && parts->bad.size() == load->bad.size(),
            "parts change the number of lines");
    for (std::size_t index = 0; index < load->bad.size(); ++index)
        require(parts->bad[index].to_string() == load->bad[index].to_string(), "parts change a bad row");
    for (std::size_t index = 0; index < shape->columns.size(); ++index) {
        for (std::size_t row = 0; row < load->table->rows; ++row) {
            require(load->table->data[index]->same(row, Column::slice(parts->table->data[index], row, 1), 0),
                    "parts change a value");
        }
    }

    storage::CsvReader reader(text, shape->delimiter);
    storage::CsvRecord record;
    std::size_t records = 0;
    while (reader.next(record))
        ++records;
    require(records == load->table->rows + load->bad.size() + load->blank + (shape->header ? 1 : 0),
            "a record was lost");
    for (const storage::BadRow& row : load->bad) {
        const std::string problem = row.to_string();
        require(!row.reason.empty(), "a bad row has no reason");
        require(row.line >= 1 && row.line <= load->lines, "the line does not exist");
        require(utf8::find_invalid(problem) == problem.size(), "a message is not UTF-8");
    }
    for (std::size_t index = 0; index < shape->columns.size(); ++index) {
        const auto& column = load->table->data[index];
        require(column->size() == load->table->rows, "a column has another length");
        if (!column->type().is(TypeId::varchar))
            continue;
        for (std::size_t row = 0; row < column->size(); ++row) {
            const std::string_view value = column->values<std::string_view>()[row];
            require(utf8::find_invalid(value) == value.size(), "a text is not UTF-8");
        }
    }
    // Types that were found from all records have to hold all of them.
    if (shape->sampled < storage::csv_sample) {
        for (const storage::BadRow& row : load->bad) {
            require(row.expected.empty() || row.column.empty() || row.expected == "VARCHAR",
                    "a value does not fit the type that was found from it");
        }
    }
    return 0;
}

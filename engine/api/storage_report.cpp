#include "engine/api/storage_report.hpp"

#include "engine/common/guard.hpp"

#include "engine/storage/table_file.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <string>

namespace quarry {

namespace {

using storage::Encoding;
using storage::encoding_count;
using storage::Segment;

/// "dictionary", or "dictionary 3, plain 1" if the row groups differ.
std::string encodings_of(const storage::StoredColumn& column) {
    std::array<std::size_t, encoding_count> counts{};
    for (const Segment& segment : column.segments)
        ++counts[static_cast<std::size_t>(segment.encoding)];
    const bool one = std::ranges::count_if(counts, [](std::size_t count) { return count > 0; }) == 1;
    std::string text;
    for (const Encoding encoding : storage::all_encodings) {
        const std::size_t count = counts[static_cast<std::size_t>(encoding)];
        if (count == 0)
            continue;
        text += (text.empty() ? "" : ", ") + std::string(storage::name(encoding));
        if (!one)
            text += std::format(" {}", count);
    }
    return text;
}

/// The bytes that the writer expected from its sample, the smallest first.
std::string reason_for(const storage::StoredColumn& column) {
    struct Sum {
        Encoding encoding;
        std::uint64_t bytes;
    };
    std::vector<Sum> sums;
    std::string rejected;
    for (const Encoding encoding : storage::all_encodings) {
        const auto number = static_cast<unsigned>(encoding);
        std::uint64_t bytes = 0;
        std::size_t wrong = 0;
        bool possible = !column.segments.empty();
        for (const Segment& segment : column.segments) {
            possible = possible && segment.estimates[number] != storage::no_estimate;
            bytes += possible ? segment.estimates[number] : 0;
            wrong += (std::uint32_t{segment.rejected} >> number) & 1U;
        }
        if (possible)
            sums.push_back({encoding, bytes});
        if (wrong > 0)
            rejected += std::format("; {} was larger than expected in {}", storage::name(encoding), wrong);
    }
    std::ranges::stable_sort(sums, {}, &Sum::bytes);
    std::string text;
    for (const Sum& sum : sums)
        text += std::format("{}{} {}", text.empty() ? "expected bytes: " : ", ", storage::name(sum.encoding),
                            sum.bytes);
    return text + rejected;
}

Result<QueryResult> report_on(const storage::Table& table) {
    if (!table.stored) {
        return fail(ErrorCode::binding, std::format("table {} is not in a file", table.name),
                    "write it with .save FILE");
    }
    const Type text{TypeId::varchar};
    const Type number{TypeId::bigint};
    const std::vector<ColumnInfo> columns = {
        {"column", text},         {"type", text},    {"encoding", text},    {"plain_bytes", number},
        {"stored_bytes", number}, {"nulls", number}, {"different", number}, {"reason", text}};
    std::vector<std::shared_ptr<Column>> data;
    data.reserve(columns.size());
    for (const ColumnInfo& column : columns)
        data.push_back(std::make_shared<Column>(column.type));
    const auto add_text = [&](std::size_t column, const std::string& value) {
        data[column]->append_value(std::string_view(value));
    };
    const auto add_number = [&](std::size_t column, std::uint64_t value) {
        data[column]->append_value(static_cast<std::int64_t>(value));
    };
    for (std::size_t index = 0; index < table.columns.size(); ++index) {
        const storage::StoredColumn& column = table.stored->data[index];
        std::uint64_t plain = 0;
        std::uint64_t stored = 0;
        for (const Segment& segment : column.segments) {
            const bool some = segment.nulls > 0 && segment.nulls < segment.rows;
            plain += segment.estimates[static_cast<std::size_t>(Encoding::plain)] +
                     (some ? (segment.rows + std::uint64_t{7}) / 8 : 0);
            stored += segment.size;
        }
        add_text(0, table.columns[index].name);
        add_text(1, table.columns[index].type.to_string());
        add_text(2, encodings_of(column));
        add_number(3, plain);
        add_number(4, stored);
        add_number(5, table.statistics->columns[index].nulls);
        add_number(6, table.statistics->columns[index].distinct);
        add_text(7, reason_for(column));
    }
    return QueryResult(columns, {data.begin(), data.end()}, table.columns.size(), default_vector_size);
}

} // namespace

Result<QueryResult> storage_report(const storage::Table& table) {
    return guarded([&] { return report_on(table); });
}

} // namespace quarry

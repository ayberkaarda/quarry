#include "engine/common/bytes.hpp"
#include "engine/common/text.hpp"
#include "engine/common/utf8.hpp"
#include "engine/common/values.hpp"
#include "engine/storage/checksum.hpp"
#include "engine/storage/table_file.hpp"

#include <algorithm>
#include <bit>
#include <format>
#include <limits>
#include <set>
#include <span>
#include <type_traits>
#include <utility>

namespace quarry::storage {

namespace {

constexpr std::string_view again = "load the data again; nothing is read from a damaged row group";

/// Reads the list of tables. Everything in it can be wrong, although its checksum is right.
class ListReader {
  public:
    ListReader(SourcePtr source, std::string_view list, std::uint64_t end)
        : source_(std::move(source)), reader_(list), end_(end) {}

    Result<std::vector<TablePtr>> read() {
        // Every table has at least a name, its rows, and one column.
        const std::size_t count = reader_.take_count(smallest_table);
        std::vector<TablePtr> tables;
        std::set<std::string> names;
        for (std::size_t index = 0; index < count; ++index) {
            QUARRY_TRY(table, read_table());
            if (!names.insert(lower_case(table->name)).second)
                return wrong("two tables have the same name");
            tables.push_back(std::move(table));
        }
        if (reader_.failed() || !reader_.at_end())
            return wrong("its length does not fit");
        if (offset_ != end_)
            return wrong("the segments have another size than the file");
        return tables;
    }

  private:
    // The fixed parts: a type and statistics of a column, and a segment without values.
    static constexpr std::size_t smallest_column = 4 + 3 + 8 + 4 + 1 + 1;
    static constexpr std::size_t smallest_table = 4 + 8 + 4 + smallest_column;
    static constexpr std::size_t smallest_segment = 4 + 4 + 4 + 1 + 4 * encoding_count + 1;

    [[nodiscard]] std::unexpected<Error> wrong(std::string_view reason) const {
        const std::string place = table_.empty()    ? std::string()
                                  : column_.empty() ? std::format(", table {}", table_)
                                                    : std::format(", table {}, column {}", table_, column_);
        return fail(ErrorCode::damaged,
                    std::format("the list of tables in {} is damaged: {}{}", source_->name(), reason, place));
    }

    Result<TablePtr> read_table() {
        table_.clear();
        column_.clear();
        auto stored = std::make_shared<StoredTable>();
        stored->source = source_;
        QUARRY_ASSIGN(stored->name, read_name());
        table_ = stored->name;
        const auto rows = reader_.take<std::uint64_t>();
        const std::size_t columns = reader_.take_count(smallest_column);
        if (columns == 0)
            return wrong("there are no columns");
        auto statistics = std::make_shared<TableStatistics>();
        std::set<std::string> names;
        for (std::size_t index = 0; index < columns; ++index) {
            column_.clear();
            ColumnInfo column;
            QUARRY_ASSIGN(column.name, read_name());
            column_ = column.name;
            if (!names.insert(lower_case(column.name)).second)
                return wrong("two columns have the same name");
            QUARRY_ASSIGN(column.type, read_type());
            QUARRY_TRY(known, read_statistics(column.type, rows));
            stored->columns.push_back(std::move(column));
            statistics->columns.push_back(std::move(known));
        }
        column_.clear();
        // Every segment needs some bytes in the list, so this also limits the number of rows.
        const std::uint64_t groups = rows / group_rows + (rows % group_rows == 0 ? 0 : 1);
        if (groups > reader_.rest().size() / smallest_segment / columns ||
            rows > std::numeric_limits<std::size_t>::max() - group_rows)
            return wrong("there are not enough segments for the rows");
        stored->rows = static_cast<std::size_t>(rows);
        QUARRY_CHECK(read_segments(*stored, static_cast<std::size_t>(groups)));
        for (std::size_t index = 0; index < columns; ++index) {
            std::uint64_t nulls = 0;
            for (const Segment& segment : stored->data[index].segments)
                nulls += segment.nulls;
            ColumnStatistics& known = statistics->columns[index];
            known.nulls = nulls;
            column_ = stored->columns[index].name;
            if (known.distinct > rows - nulls || known.sampled > rows - nulls)
                return wrong("the statistics have more values than the table");
        }
        auto table = std::make_shared<Table>();
        table->name = stored->name;
        table->columns = stored->columns;
        table->rows = stored->rows;
        table->stored = std::move(stored);
        table->statistics = std::move(statistics);
        return table;
    }

    Result<std::string> read_name() {
        const std::string_view name = reader_.take_text();
        if (reader_.failed())
            return wrong("its length does not fit");
        if (utf8::find_invalid(name) != name.size())
            return wrong("a name is not UTF-8");
        return std::string(name);
    }

    Result<Type> read_type() {
        const auto id = reader_.take<std::uint8_t>();
        const auto width = reader_.take<std::uint8_t>();
        const auto scale = reader_.take<std::uint8_t>();
        if (id > static_cast<std::uint8_t>(TypeId::varchar))
            return wrong("there is no such type");
        const Type type{static_cast<TypeId>(id), width, scale};
        const bool good = type.is(TypeId::decimal)
                              ? width >= 1 && width <= max_decimal_width && scale <= width
                              : width == 0 && scale == 0;
        if (!good)
            return wrong("a type has a wrong number of digits");
        return type;
    }

    /// One value, copied into a column. A text may end with the byte FF if `above`.
    template <class T>
    [[nodiscard]] bool read_value(Column& column, bool above = false) {
        if constexpr (std::is_same_v<T, std::string_view>) {
            const std::string_view text = reader_.take_text();
            const std::string_view checked =
                above && text.ends_with('\xff') ? text.substr(0, text.size() - 1) : text;
            if (reader_.failed() || utf8::find_invalid(checked) != checked.size())
                return false;
            column.append_value(text);
            return true;
        } else {
            const T value = reader_.take<T>();
            column.append_value(value);
            return !reader_.failed() && is_possible(column.type(), Vector::constant(column.type(), value), 1);
        }
    }

    Result<std::shared_ptr<const Column>> read_values(const Type& type) {
        const auto count = reader_.take<std::uint8_t>();
        auto column = std::make_shared<Column>(type);
        const bool good = dispatch(type.physical(), [&]<class T>() {
            for (std::size_t index = 0; index < count; ++index) {
                if (!read_value<T>(*column))
                    return false;
            }
            return true;
        });
        if (!good)
            return wrong("a value of the statistics is not possible");
        return column;
    }

    Result<ColumnStatistics> read_statistics(const Type& type, std::uint64_t rows) {
        ColumnStatistics result;
        result.distinct = reader_.take<std::uint64_t>();
        result.sampled = reader_.take<std::uint32_t>();
        QUARRY_ASSIGN(result.histogram, read_values(type));
        const Column& histogram = *result.histogram;
        for (std::size_t index = 1; index < histogram.size(); ++index) {
            if (histogram.order_of(index - 1, index) > 0)
                return wrong("the histogram is not in order");
        }
        QUARRY_ASSIGN(result.common, read_values(type));
        std::uint64_t total = 0;
        bool falling = true;
        for (std::size_t index = 0; index < result.common->size(); ++index) {
            const auto count = reader_.take<std::uint32_t>();
            falling = falling && count > 0 && (index == 0 || count <= result.common_counts.back());
            result.common_counts.push_back(count);
            total += count;
        }
        if (reader_.failed())
            return wrong("its length does not fit");
        if (result.common->size() > most_common_values || !falling)
            return wrong("the most common values are not possible");
        // Whoever has a histogram or common values can divide by the size of the sample.
        const std::size_t expected = result.sampled == 0 ? 0 : histogram_parts + 1;
        if (total > result.sampled || result.sampled > rows || histogram.size() != expected)
            return wrong("the statistics contradict each other");
        return result;
    }

    Result<void> read_segments(StoredTable& table, std::size_t groups) {
        std::vector<std::shared_ptr<Column>> smallest;
        std::vector<std::shared_ptr<Column>> largest;
        for (const ColumnInfo& column : table.columns) {
            smallest.push_back(std::make_shared<Column>(column.type));
            largest.push_back(std::make_shared<Column>(column.type));
            table.data.push_back({{}, smallest.back(), largest.back()});
        }
        for (std::size_t group = 0; group < groups; ++group) {
            for (std::size_t index = 0; index < table.columns.size(); ++index) {
                column_ = table.columns[index].name;
                const auto rows = std::min(group_rows, table.rows - group * group_rows);
                QUARRY_TRY_CONST(segment, read_segment(static_cast<std::uint32_t>(rows)));
                const Type& type = table.columns[index].type;
                if (segment.nulls == segment.rows) {
                    if (segment.size != 0 || segment.encoding != Encoding::constant)
                        return wrong("a segment without values has bytes");
                    smallest[index]->append_null();
                    largest[index]->append_null();
                } else {
                    const bool good = !type.is(TypeId::null) && dispatch(type.physical(), [&]<class T>() {
                        return read_value<T>(*smallest[index]) && read_value<T>(*largest[index], true) &&
                               order<T>(smallest[index]->values<T>().back(),
                                        largest[index]->values<T>().back()) <= 0;
                    });
                    if (!good)
                        return wrong("a zone map is not possible");
                }
                table.data[index].segments.push_back(segment);
            }
        }
        column_.clear();
        return {};
    }

    Result<Segment> read_segment(std::uint32_t rows) {
        Segment segment;
        segment.offset = offset_;
        segment.rows = rows;
        segment.size = reader_.take<std::uint32_t>();
        segment.checksum = reader_.take<std::uint32_t>();
        segment.nulls = reader_.take<std::uint32_t>();
        const auto encoding = reader_.take<std::uint8_t>();
        for (std::uint64_t& estimate : segment.estimates) {
            const auto value = reader_.take<std::uint32_t>();
            estimate = value == UINT32_MAX ? no_estimate : value;
        }
        segment.rejected = reader_.take<std::uint8_t>();
        if (reader_.failed())
            return wrong("its length does not fit");
        if (encoding >= encoding_count || segment.rejected >= 1U << encoding_count)
            return wrong("there is no such encoding");
        segment.encoding = static_cast<Encoding>(encoding);
        if (segment.nulls > rows)
            return wrong("a segment has more nulls than rows");
        if (segment.size > end_ - offset_)
            return wrong("a segment is behind the end of the file");
        offset_ += segment.size;
        return segment;
    }

    SourcePtr source_;
    ByteReader reader_;
    std::uint64_t offset_ = header_size; // where the next segment begins
    std::uint64_t end_;                  // of all segments
    std::string table_;                  // for messages
    std::string column_;
};

/// One byte for each row from one bit. Empty if the bits are wrong.
std::shared_ptr<std::vector<std::uint8_t>> read_validity(std::string_view bits, std::size_t rows,
                                                         std::size_t nulls) {
    std::size_t valid = 0;
    for (const char byte : bits)
        valid += static_cast<std::size_t>(std::popcount(static_cast<unsigned char>(byte)));
    if (valid != rows - nulls ||
        (rows % 8 != 0 && (static_cast<unsigned char>(bits.back()) >> (rows % 8)) != 0))
        return nullptr;
    auto validity = std::make_shared<std::vector<std::uint8_t>>(rows);
    for (std::size_t row = 0; row < rows; ++row)
        (*validity)[row] = (std::uint32_t{static_cast<unsigned char>(bits[row / 8])} >> (row % 8)) & 1U;
    return validity;
}

/// Puts the values, which have no nulls between them, into their rows.
void spread(DecodedValues& values, const std::vector<std::uint8_t>& validity) {
    if (values.codes) {
        auto codes = std::make_shared<std::vector<std::uint32_t>>(validity.size());
        std::size_t next = 0;
        for (std::size_t row = 0; row < validity.size(); ++row) {
            if (validity[row] != 0)
                (*codes)[row] = (*values.codes)[next++];
        }
        values.codes = std::move(codes);
        return;
    }
    if (values.entries.is_constant())
        return;
    Vector rows = Vector::create(values.entries.type(), validity.size());
    dispatch(rows.type().physical(), [&]<class T>() {
        T* const to = rows.mutable_values<T>();
        const T* from = values.entries.values<T>();
        for (std::size_t row = 0; row < validity.size(); ++row) {
            if (validity[row] != 0)
                to[row] = *from++;
        }
    });
    rows.keep_texts_of(values.entries);
    values.entries = std::move(rows);
    values.entry_count = validity.size();
}

} // namespace

Vector SegmentValues::rows(std::size_t begin, std::size_t count) const {
    Vector result = values_.codes ? values_.entries.gather(std::span(*values_.codes).subspan(begin, count))
                                  : values_.entries.from(begin);
    if (!validity_)
        return result;
    const std::uint8_t* const validity = validity_->data() + begin;
    if (!result.is_constant())
        return result.with_validity(validity, validity_);
    // A constant has one validity for all rows.
    const Vector constant = std::move(result);
    result = Vector::create(constant.type(), count);
    dispatch(constant.type().physical(), [&]<class T>() {
        T* const to = result.mutable_values<T>();
        for (std::size_t row = 0; row < count; ++row) {
            if (validity[row] != 0)
                to[row] = constant.at<T>(0);
        }
    });
    result.keep_texts_of(constant);
    return result.with_validity(validity, validity_);
}

std::unexpected<Error> StoredTable::damaged(std::string_view reason, std::size_t column,
                                            std::size_t group) const {
    return fail(ErrorCode::damaged,
                std::format("{}: table {}, column {}, row group {} of {}", reason, name, columns[column].name,
                            group + 1, source->name()),
                std::string(again));
}

Result<std::string> StoredTable::read_bytes(std::size_t column, std::size_t group) const {
    const Segment& segment = data[column].segments[group];
    QUARRY_TRY(bytes, source->read(segment.offset, segment.size));
    if (checksum(bytes) != segment.checksum)
        return damaged("the checksum is wrong", column, group);
    return bytes;
}

Result<SegmentValues> StoredTable::decode_segment(std::size_t column, std::size_t group,
                                                  std::string bytes) const {
    const Segment& segment = data[column].segments[group];
    const Type& type = columns[column].type;
    if (segment.nulls == segment.rows)
        return SegmentValues(DecodedValues{Vector::null(type), 1, nullptr}, nullptr);
    const auto owner = std::make_shared<const std::string>(std::move(bytes));
    std::string_view values = *owner;
    std::shared_ptr<std::vector<std::uint8_t>> validity;
    if (segment.nulls > 0) {
        const std::size_t size = (std::size_t{segment.rows} + 7) / 8;
        if (size > values.size())
            return damaged("the segment is too short", column, group);
        validity = read_validity(values.substr(0, size), segment.rows, segment.nulls);
        if (!validity)
            return damaged("the marks of the nulls do not fit", column, group);
        values.remove_prefix(size);
    }
    auto decoded = decode(type, segment.encoding, values, segment.rows - segment.nulls, owner);
    if (!decoded)
        return damaged(decoded.error(), column, group);
    if (validity)
        spread(*decoded, *validity);
    return SegmentValues(std::move(*decoded), std::move(validity));
}

Result<SegmentValues> StoredTable::read_segment(std::size_t column, std::size_t group) const {
    QUARRY_TRY(bytes, read_bytes(column, group));
    return decode_segment(column, group, std::move(bytes));
}

Result<std::vector<TablePtr>> open_tables(const SourcePtr& source) {
    const std::string& name = source->name();
    const std::uint64_t size = source->size();
    if (size < header_size)
        return fail(ErrorCode::damaged, std::format("{} is no .qry file: it is too short", name));
    QUARRY_TRY_CONST(header, source->read(0, header_size));
    if (!header.starts_with(header_magic))
        return fail(ErrorCode::damaged, std::format("{} is no .qry file", name),
                    "a CSV file is read with quarry load");
    ByteReader rest(std::string_view(header).substr(header_magic.size()));
    const auto version = rest.take<std::uint32_t>();
    if (rest.take<std::uint32_t>() != checksum(std::string_view(header).substr(0, header_size - 4)))
        return fail(ErrorCode::damaged, std::format("the first bytes of {} are damaged", name));
    if (version != format_version)
        return fail(ErrorCode::file,
                    std::format("{} has version {} of the format, and this program reads version {}", name,
                                version, format_version),
                    "open it with a newer version of quarry");
    const auto cut = [&] {
        return fail(ErrorCode::damaged, std::format("{} is damaged at its end, or a part is missing", name));
    };
    if (size < header_size + trailer_size)
        return cut();
    QUARRY_TRY_CONST(trailer, source->read(size - trailer_size, trailer_size));
    if (!trailer.ends_with(trailer_magic))
        return cut();
    ByteReader end(trailer);
    const auto length = end.take<std::uint32_t>();
    const auto expected = end.take<std::uint32_t>();
    if (length > size - header_size - trailer_size)
        return cut();
    // With the length behind it, because the checksum is for both.
    const std::uint64_t begin = size - trailer_size - length;
    QUARRY_TRY_CONST(list, source->read(begin, std::uint64_t{length} + 4));
    if (checksum(list) != expected)
        return fail(ErrorCode::damaged,
                    std::format("the checksum of the list of tables in {} is wrong", name));
    return ListReader(source, std::string_view(list).substr(0, length), begin).read();
}

Result<void> verify(const StoredTable& table) {
    for (std::size_t group = 0; group < table.groups(); ++group) {
        for (std::size_t column = 0; column < table.data.size(); ++column) {
            QUARRY_TRY_CONST(values, table.read_segment(column, group));
            const StoredColumn& data = table.data[column];
            const Vector rows = values.rows(0, data.segments[group].rows);
            const bool good = dispatch(rows.type().physical(), [&]<class T>() {
                for (std::size_t row = 0; row < data.segments[group].rows; ++row) {
                    if (rows.is_valid(row) &&
                        (order<T>(rows.at<T>(row), data.smallest->values<T>()[group]) < 0 ||
                         order<T>(rows.at<T>(row), data.largest->values<T>()[group]) > 0))
                        return false;
                }
                return true;
            });
            if (!good)
                return table.damaged("a value is outside of the zone map", column, group);
        }
    }
    return {};
}

Result<TablePtr> in_memory(const TablePtr& table, const WorkOptions& work) {
    if (!table->stored)
        return table;
    const StoredTable& stored = *table->stored;
    auto result = std::make_shared<Table>(*table);
    result->stored = nullptr;
    result->data.resize(stored.data.size());
    DiscardAtEnd half_done(work.workers, result, rough_bytes(*result));
    QUARRY_CHECK(run_tasks(work.workers, stored.data.size(), [&](std::size_t column) -> Result<void> {
        const auto data = std::make_shared<Column>(stored.columns[column].type);
        result->data[column] = data;
        for (std::size_t group = 0; group < stored.groups(); ++group) {
            QUARRY_CHECK(work.check());
            QUARRY_TRY_CONST(values, stored.read_segment(column, group));
            const std::size_t rows = stored.data[column].segments[group].rows;
            data->append(values.rows(0, rows), SelectionVector::all(rows));
        }
        return {};
    }));
    half_done.keep();
    return result;
}

} // namespace quarry::storage

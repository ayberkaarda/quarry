#include "engine/common/bytes.hpp"
#include "engine/common/text.hpp"
#include "engine/common/utf8.hpp"
#include "engine/common/values.hpp"
#include "engine/storage/checksum.hpp"
#include "engine/storage/table_file.hpp"

#include <algorithm>
#include <format>
#include <memory>
#include <type_traits>
#include <utility>

namespace quarry::storage {

namespace {

/// A segment with more text would need more than 32 bits for its size.
constexpr std::uint64_t most_text = 4'000'000'000;

template <class T>
void put_value(std::string& out, const T& value) {
    if constexpr (std::is_same_v<T, std::string_view>) {
        put_text(out, value);
    } else {
        put(out, value);
    }
}

void put_values(std::string& out, const Column& column) {
    put(out, static_cast<std::uint8_t>(column.size()));
    dispatch(column.type().physical(), [&]<class T>() {
        for (const T value : column.values<T>())
            put_value(out, value);
    });
}

std::uint32_t saturated(std::uint64_t value) {
    return static_cast<std::uint32_t>(std::min<std::uint64_t>(value, UINT32_MAX));
}

void put_statistics(std::string& out, const ColumnStatistics& statistics) {
    put(out, statistics.distinct);
    put(out, statistics.sampled);
    put_values(out, *statistics.histogram);
    put_values(out, *statistics.common);
    for (const std::uint32_t count : statistics.common_counts)
        put(out, count);
}

} // namespace

struct TableWriter::State {
    State(ByteSink& to, WorkOptions how) : sink(to), work(std::move(how)) {}

    ByteSink& sink;
    WorkOptions work;
    bool begun = false;
    std::uint64_t tables = 0;
    std::vector<std::string> names;
    std::string list; // of the finished tables

    // The table that is written now.
    std::string name;
    std::vector<ColumnInfo> columns;
    std::vector<Type> types;
    std::uint64_t rows = 0;
    std::uint64_t groups = 0;
    std::unique_ptr<RowStore> waiting; // less than a row group
    std::unique_ptr<StatisticsCollector> statistics;
    std::string segments; // their descriptions

    /// What goes into the file, and its description.
    struct Written {
        std::string bytes;
        std::string description;
    };

    [[nodiscard]] Result<void> write_header();
    [[nodiscard]] Result<void> write_group(const std::vector<Vector>& vectors, std::size_t count);
    [[nodiscard]] Result<Written> make_segment(const Vector& vector, std::size_t count,
                                               std::size_t column) const;
    [[nodiscard]] Result<void> copy_segments(const StoredTable& table);
    static void describe(std::string& to, const Segment& segment, const Vector& smallest,
                         const Vector& largest);
};

Result<void> TableWriter::State::write_header() {
    if (begun)
        return {};
    begun = true;
    std::string bytes(header_magic);
    put(bytes, format_version);
    put(bytes, checksum(bytes));
    return sink.write(bytes);
}

void TableWriter::State::describe(std::string& to, const Segment& segment, const Vector& smallest,
                                  const Vector& largest) {
    put(to, segment.size);
    put(to, segment.checksum);
    put(to, segment.nulls);
    put(to, static_cast<std::uint8_t>(segment.encoding));
    for (const std::uint64_t estimate : segment.estimates)
        put(to, estimate == no_estimate ? UINT32_MAX : std::min(saturated(estimate), UINT32_MAX - 1));
    put(to, segment.rejected);
    if (segment.nulls == segment.rows)
        return;
    dispatch(smallest.type().physical(), [&]<class T>() {
        put_value(to, smallest.at<T>(0));
        put_value(to, largest.at<T>(0));
    });
}

Result<TableWriter::State::Written> TableWriter::State::make_segment(const Vector& vector, std::size_t count,
                                                                     std::size_t column) const {
    Written result;
    Segment segment;
    segment.rows = static_cast<std::uint32_t>(count);
    std::vector<std::uint32_t> valid;
    if (vector.has_validity()) {
        valid.reserve(count);
        for (std::size_t row = 0; row < count; ++row) {
            if (vector.is_valid(row))
                valid.push_back(static_cast<std::uint32_t>(row));
        }
        segment.nulls = static_cast<std::uint32_t>(count - valid.size());
    }
    if (segment.nulls == segment.rows) {
        segment.encoding = Encoding::constant;
        segment.estimates.fill(0);
        describe(result.description, segment, vector, vector);
        return result;
    }
    std::string& bytes = result.bytes;
    Vector values = vector;
    if (segment.nulls > 0) {
        bytes.resize((count + 7) / 8);
        for (const std::uint32_t row : valid) {
            const auto bit = static_cast<unsigned char>(1U << (row % 8));
            bytes[row / 8] = static_cast<char>(static_cast<unsigned char>(bytes[row / 8]) | bit);
        }
        values = vector.gather(valid);
    } else if (vector.is_constant()) {
        values = Vector::create(vector.type(), count);
        dispatch(vector.type().physical(),
                 [&]<class T>() { std::fill_n(values.mutable_values<T>(), count, vector.at<T>(0)); });
    }
    const std::size_t value_count = count - segment.nulls;
    return dispatch(vector.type().physical(), [&]<class T>() -> Result<Written> {
        const T* const items = values.values<T>();
        T smallest = items[0];
        T largest = items[0];
        std::uint64_t text_size = 0;
        for (std::size_t index = 0; index < value_count; ++index) {
            if (order<T>(items[index], smallest) < 0)
                smallest = items[index];
            if (order<T>(items[index], largest) > 0)
                largest = items[index];
            if constexpr (std::is_same_v<T, std::string_view>)
                text_size += items[index].size();
        }
        const auto too_large = [&] {
            return fail(ErrorCode::limit, std::format("more than 4 GB of text in one row group: table {}, "
                                                      "column {}, row group {}",
                                                      name, columns[column].name, groups + 1));
        };
        if (text_size > most_text)
            return too_large();
        const EncodedValues encoded = encode(values, value_count);
        bytes += encoded.bytes;
        if (bytes.size() > UINT32_MAX)
            return too_large();
        segment.encoding = encoded.encoding;
        segment.estimates = encoded.estimates;
        segment.rejected = encoded.rejected;
        segment.size = static_cast<std::uint32_t>(bytes.size());
        segment.checksum = checksum(bytes);
        if constexpr (std::is_same_v<T, std::string_view>) {
            std::string above(cut_text(largest, zone_text));
            if (above.size() < largest.size())
                above += '\xff';
            describe(result.description, segment, Vector::text(cut_text(smallest, zone_text)),
                     Vector::text(above));
        } else {
            describe(result.description, segment, Vector::constant(vector.type(), smallest),
                     Vector::constant(vector.type(), largest));
        }
        return std::move(result);
    });
}

Result<void> TableWriter::State::write_group(const std::vector<Vector>& vectors, std::size_t count) {
    QUARRY_CHECK(write_header());
    std::vector<Written> written(vectors.size());
    QUARRY_CHECK(run_tasks(work.workers, vectors.size(), [&](std::size_t column) -> Result<void> {
        QUARRY_CHECK(work.check());
        QUARRY_ASSIGN(written[column], make_segment(vectors[column], count, column));
        return {};
    }));
    for (const Written& segment : written) {
        QUARRY_CHECK(sink.write(segment.bytes));
        segments += segment.description;
    }
    ++groups;
    return {};
}

Result<void> TableWriter::State::copy_segments(const StoredTable& table) {
    QUARRY_CHECK(write_header());
    for (std::size_t group = 0; group < table.groups(); ++group) {
        for (std::size_t column = 0; column < table.data.size(); ++column) {
            QUARRY_CHECK(work.check());
            QUARRY_TRY_CONST(bytes, table.read_bytes(column, group));
            QUARRY_CHECK(sink.write(bytes));
            const StoredColumn& data = table.data[column];
            describe(segments, data.segments[group], Column::slice(data.smallest, group, 1),
                     Column::slice(data.largest, group, 1));
        }
    }
    rows = table.rows;
    return {};
}

TableWriter::TableWriter(ByteSink& sink, WorkOptions work)
    : state_(std::make_unique<State>(sink, std::move(work))) {}
TableWriter::~TableWriter() = default;

Result<void> TableWriter::begin_table(std::string_view name, const std::vector<ColumnInfo>& columns) {
    State& state = *state_;
    // The reader refuses the same things.
    const auto good = [](std::string_view text) { return utf8::find_invalid(text) == text.size(); };
    for (const std::string& other : state.names) {
        if (same_name(other, name))
            return fail(ErrorCode::binding, std::format("there are two tables {}", name));
    }
    if (!good(name) || columns.empty() || columns.size() > UINT32_MAX)
        return fail(ErrorCode::binding, "a table in a file needs a name in UTF-8 and at least one column");
    std::vector<std::string> names;
    for (const ColumnInfo& column : columns) {
        if (!good(column.name))
            return fail(ErrorCode::binding,
                        std::format("a column of table {} has a name that is not UTF-8", name));
        names.push_back(lower_case(column.name));
    }
    std::ranges::sort(names);
    if (const auto twice = std::ranges::adjacent_find(names); twice != names.end())
        return fail(ErrorCode::binding, std::format("table {} has two columns {}", name, *twice));
    state.name = name;
    state.names.emplace_back(name);
    state.columns = columns;
    state.types.clear();
    for (const ColumnInfo& column : columns)
        state.types.push_back(column.type);
    state.rows = 0;
    state.groups = 0;
    state.waiting = std::make_unique<RowStore>(state.types);
    state.statistics = std::make_unique<StatisticsCollector>(state.types);
    state.segments.clear();
    return {};
}

Result<void> TableWriter::add(const DataChunk& chunk) {
    State& state = *state_;
    state.rows += chunk.selection.count();
    state.statistics->add(chunk);
    // A whole row group from memory needs no copy.
    if (state.waiting->rows() == 0 && chunk.selection.is_all() && chunk.selection.count() == group_rows)
        return state.write_group(chunk.columns, group_rows);
    for (std::size_t begin = 0; begin < chunk.selection.count();) {
        const std::size_t room = group_rows - state.waiting->rows();
        const std::size_t count = std::min(room, chunk.selection.count() - begin);
        DataChunk part = chunk;
        part.selection = chunk.selection.part(begin, count);
        state.waiting->append(part);
        begin += count;
        if (state.waiting->rows() == group_rows)
            QUARRY_CHECK(flush());
    }
    return {};
}

Result<void> TableWriter::flush() {
    State& state = *state_;
    const std::size_t count = state.waiting->rows();
    if (count == 0)
        return {};
    std::vector<Vector> vectors;
    vectors.reserve(state.types.size());
    for (const auto& column : state.waiting->columns())
        vectors.push_back(Column::slice(column, 0, count));
    QUARRY_CHECK(state.write_group(vectors, count));
    state.waiting = std::make_unique<RowStore>(state.types);
    return {};
}

Result<void> TableWriter::end_table(StatisticsPtr statistics) {
    State& state = *state_;
    QUARRY_CHECK(flush());
    if (!statistics)
        statistics = state.statistics->finish();
    std::string& list = state.list;
    put_text(list, state.name);
    put(list, state.rows);
    put(list, static_cast<std::uint32_t>(state.columns.size()));
    for (std::size_t index = 0; index < state.columns.size(); ++index) {
        const ColumnInfo& column = state.columns[index];
        put_text(list, column.name);
        put(list, static_cast<std::uint8_t>(column.type.id));
        put(list, column.type.width);
        put(list, column.type.scale);
        put_statistics(list, statistics->columns[index]);
    }
    list += state.segments;
    ++state.tables;
    return {};
}

Result<void> TableWriter::write(const Table& table) {
    QUARRY_CHECK(begin_table(table.name, table.columns));
    if (table.stored) {
        QUARRY_CHECK(state_->copy_segments(*table.stored));
        return end_table(table.statistics);
    }
    for (std::size_t begin = 0; begin < table.rows; begin += group_rows) {
        DataChunk chunk;
        chunk.size = std::min(group_rows, table.rows - begin);
        chunk.selection = SelectionVector::all(chunk.size);
        chunk.columns.reserve(table.data.size());
        for (const auto& column : table.data)
            chunk.columns.push_back(Column::slice(column, begin, chunk.size));
        if (!table.statistics)
            state_->statistics->add(chunk);
        state_->rows += chunk.size;
        QUARRY_CHECK(state_->write_group(chunk.columns, chunk.size));
    }
    return end_table(table.statistics);
}

Result<void> TableWriter::finish() {
    State& state = *state_;
    QUARRY_CHECK(state.write_header());
    std::string bytes;
    put(bytes, static_cast<std::uint32_t>(state.tables));
    bytes += state.list;
    if (bytes.size() > UINT32_MAX)
        return fail(ErrorCode::limit, "the list of tables in the file would need more than 4 GB");
    put(bytes, static_cast<std::uint32_t>(bytes.size()));
    put(bytes, checksum(bytes));
    bytes += trailer_magic;
    return state.sink.write(bytes);
}

} // namespace quarry::storage

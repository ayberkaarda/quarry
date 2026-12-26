#include "engine/common/bytes.hpp"
#include "engine/common/text.hpp"
#include "engine/storage/checksum.hpp"
#include "engine/storage/table_file.hpp"
#include "random_values.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <limits>
#include <string>
#include <vector>

using namespace quarry;
using namespace quarry::storage;
using namespace quarry::test;

namespace {

class TextSink : public ByteSink {
  public:
    Result<void> write(std::string_view bytes) override {
        text += bytes;
        return {};
    }
    std::string text;
};

TablePtr make_table(std::string name, std::vector<ColumnInfo> columns,
                    std::vector<std::shared_ptr<const Column>> data) {
    auto table = std::make_shared<Table>();
    table->name = std::move(name);
    table->columns = std::move(columns);
    table->rows = data.empty() ? 0 : data[0]->size();
    table->data = std::move(data);
    return table;
}

std::string file_of(const std::vector<TablePtr>& tables) {
    TextSink sink;
    TableWriter writer(sink);
    for (const TablePtr& table : tables)
        REQUIRE(writer.write(*table));
    REQUIRE(writer.finish());
    return sink.text;
}

std::vector<TablePtr> tables_of(const std::string& bytes) {
    auto tables = open_tables(memory_source(bytes));
    INFO((tables ? "" : tables.error().message));
    REQUIRE(tables);
    return *tables;
}

bool same_rows(const Table& a, const Table& b) {
    if (a.columns != b.columns || a.rows != b.rows)
        return false;
    for (std::size_t column = 0; column < a.data.size(); ++column) {
        const Vector left = Column::slice(a.data[column], 0, a.rows);
        const Vector right = Column::slice(b.data[column], 0, b.rows);
        for (std::size_t row = 0; row < a.rows; ++row) {
            if (!same_bits(left, row, right, row))
                return false;
        }
    }
    return true;
}

/// Two tables with every type, every encoding and nulls. Small, but made so that the
/// same file is written everywhere.
std::vector<TablePtr> example() {
    std::vector<ColumnInfo> columns;
    std::vector<std::shared_ptr<Column>> data;
    const auto add = [&](const char* name, Type type) {
        columns.push_back({name, type});
        data.push_back(std::make_shared<Column>(type));
        return data.back();
    };
    const auto flag = add("flag", Type{TypeId::boolean});
    const auto number = add("number", Type{TypeId::integer});
    const auto big = add("big", Type{TypeId::bigint});
    const auto price = add("price", Type::decimal(6, 2));
    const auto wide = add("wide", Type::decimal(38, 3));
    const auto real = add("real", Type{TypeId::real});
    const auto day = add("day", Type{TypeId::date});
    const auto time = add("time", Type{TypeId::timestamp});
    const auto city = add("city", Type{TypeId::varchar});
    const auto note = add("note", Type{TypeId::varchar});
    const auto nothing = add("nothing", Type{TypeId::varchar});
    const std::vector<std::string_view> cities = {"\xc4\xb0zmir", "Ankara", ""};
    const std::string text(40, 'z');
    for (std::int32_t row = 0; row < 48; ++row) {
        flag->append_value(std::uint8_t{1});
        number->append_value(row * row % 53 - 7);
        big->append_value(row < 30 ? INT64_MIN : INT64_MAX);
        price->append_value(std::int64_t{row % 7} * 12'345);
        wide->append_value(row % 2 == 0 ? *checked_negate(power_of_ten(30)) : Int128(row));
        real->append_value(row == 5   ? -0.0
                           : row == 6 ? std::numeric_limits<double>::quiet_NaN()
                           : row == 7 ? -std::numeric_limits<double>::infinity()
                                      : row / 8.0);
        day->append_value(std::int32_t{20'000} + row / 10);
        time->append_value(std::int64_t{1'700'000'000} * 1'000'000 + row * std::int64_t{60'000'000});
        if (row % 5 == 3) {
            city->append_null();
        } else {
            city->append_value(cities[static_cast<std::size_t>(row) % 3]);
        }
        note->append_value(std::string_view(text).substr(0, static_cast<std::size_t>(row * 7 % 41)));
        nothing->append_null();
    }
    const std::vector<std::shared_ptr<const Column>> shared(data.begin(), data.end());
    return {make_table("types", columns, shared),
            make_table("empty", {{"x", Type{TypeId::integer}}},
                       {std::make_shared<Column>(Type{TypeId::integer})})};
}

/// The first error that a damaged file gives, or nothing.
std::string problem_of(const std::string& bytes) {
    const auto tables = open_tables(memory_source(bytes));
    if (!tables)
        return tables.error().message;
    for (const TablePtr& table : *tables) {
        if (const auto done = verify(*table->stored); !done)
            return done.error().message;
    }
    return {};
}

/// Writes the checksums at the end again after a test has changed the list of tables.
std::string with_list(const std::string& file, const std::string& list) {
    ByteReader end(std::string_view(file).substr(file.size() - trailer_size));
    const auto length = end.take<std::uint32_t>();
    std::string bytes = list;
    put(bytes, static_cast<std::uint32_t>(list.size()));
    put(bytes, checksum(bytes));
    bytes += trailer_magic;
    return file.substr(0, file.size() - trailer_size - length) + bytes;
}
std::string list_of(const std::string& file) {
    ByteReader end(std::string_view(file).substr(file.size() - trailer_size));
    const auto length = end.take<std::uint32_t>();
    return file.substr(file.size() - trailer_size - length, length);
}

} // namespace

TEST_CASE("tables come back from a file bit by bit") {
    const std::vector<TablePtr> before = example();
    const std::string bytes = file_of(before);
    const std::vector<TablePtr> after = tables_of(bytes);
    REQUIRE(after.size() == before.size());
    for (std::size_t index = 0; index < before.size(); ++index) {
        CHECK(after[index]->name == before[index]->name);
        CHECK(after[index]->data.empty());
        const auto rows = in_memory(after[index]);
        REQUIRE(rows);
        CHECK(same_rows(*before[index], **rows));
        CHECK(verify(*after[index]->stored));
    }
    // Copied from the file, and computed again from memory: always the same bytes.
    CHECK(file_of(after) == bytes);
    CHECK(file_of({*in_memory(after[0]), *in_memory(after[1])}) == bytes);
}

// The same file on Windows, Linux and in the browser. If the format changes on purpose:
// unit_tests "write the example" makes the file again.
TEST_CASE("the file in the repository is read and written again byte by byte") {
    const auto bytes = read_file(QUARRY_EXAMPLE);
    REQUIRE(bytes);
    const std::vector<TablePtr> tables = tables_of(*bytes);
    const std::vector<TablePtr> expected = example();
    REQUIRE(tables.size() == expected.size());
    for (std::size_t index = 0; index < tables.size(); ++index)
        CHECK(same_rows(*expected[index], **in_memory(tables[index])));
    CHECK(file_of(tables) == *bytes);
    CHECK(file_of(expected) == *bytes);
}
TEST_CASE("write the example", "[.]") {
    const auto file = AtomicFile::create(QUARRY_EXAMPLE);
    REQUIRE((*file)->write(file_of(example())));
    REQUIRE((*file)->commit());
}

TEST_CASE("the example has every encoding") {
    std::vector<int> seen(encoding_count);
    for (const TablePtr& table : tables_of(file_of(example()))) {
        for (const StoredColumn& column : table->stored->data) {
            for (const Segment& segment : column.segments)
                ++seen[static_cast<std::size_t>(segment.encoding)];
        }
    }
    CHECK(std::ranges::count(seen, 0) == 0);
}

TEST_CASE("random tables of every shape come back") {
    Random random(99);
    for (const std::size_t rows : {std::size_t{0}, std::size_t{1}, std::size_t{9}, std::size_t{4'097}}) {
        for (const Shape shape : all_shapes) {
            for (const Nulls nulls : all_nulls) {
                std::vector<ColumnInfo> columns;
                std::vector<std::shared_ptr<const Column>> data;
                for (const Type& type : all_types) {
                    columns.push_back({"c" + std::to_string(columns.size()), type});
                    data.push_back(random_column(random, type, shape, nulls, rows));
                }
                CAPTURE(rows, static_cast<int>(shape), static_cast<int>(nulls));
                const TablePtr before = make_table("t", columns, data);
                const std::string bytes = file_of({before});
                const TablePtr after = tables_of(bytes)[0];
                const auto checked = verify(*after->stored);
                INFO((checked ? "" : checked.error().message));
                REQUIRE(checked);
                REQUIRE(same_rows(*before, **in_memory(after)));
                REQUIRE(file_of({after}) == bytes);
            }
        }
    }
}

TEST_CASE("row groups are full except for the last one") {
    Random random(5);
    for (const std::size_t rows : {group_rows - 1, group_rows, group_rows + 1}) {
        const std::vector<ColumnInfo> columns = {{"a", Type{TypeId::bigint}}, {"b", Type{TypeId::varchar}}};
        const TablePtr before =
            make_table("t", columns,
                       {random_column(random, columns[0].type, Shape::sorted, Nulls::some, rows),
                        random_column(random, columns[1].type, Shape::few, Nulls::none, rows)});
        const TablePtr after = tables_of(file_of({before}))[0];
        CHECK(after->stored->groups() == (rows > group_rows ? 2 : 1));
        CHECK(after->stored->data[0].segments.back().rows == (rows > group_rows ? 1 : rows));
        CHECK(verify(*after->stored));
        CHECK(same_rows(*before, **in_memory(after)));

        // Row by row in odd pieces gives the same file.
        TextSink sink;
        TableWriter writer(sink);
        REQUIRE(writer.begin_table("t", columns));
        for (std::size_t begin = 0; begin < rows; begin += 1'999) {
            DataChunk chunk;
            chunk.size = std::min<std::size_t>(1'999, rows - begin);
            chunk.selection = SelectionVector::all(chunk.size);
            for (const auto& column : before->data)
                chunk.columns.push_back(Column::slice(column, begin, chunk.size));
            REQUIRE(writer.add(chunk));
        }
        REQUIRE(writer.end_table());
        REQUIRE(writer.finish());
        CHECK(sink.text == file_of({before}));
    }
}

TEST_CASE("every changed byte is noticed") {
    std::string bytes = file_of(example());
    REQUIRE(problem_of(bytes).empty());
    std::vector<std::size_t> silent;
    for (std::size_t at = 0; at < bytes.size(); ++at) {
        const char before = bytes[at];
        for (const unsigned change : {0x01U, 0x80U, 0xffU}) {
            bytes[at] = static_cast<char>(static_cast<unsigned char>(before) ^ change);
            if (problem_of(bytes).empty())
                silent.push_back(at);
        }
        bytes[at] = before;
    }
    CHECK(silent.empty()); // no byte is without a meaning
}

TEST_CASE("every file that ends too early or too late is noticed") {
    const std::string bytes = file_of(example());
    for (std::size_t size = 0; size < bytes.size(); ++size) {
        CAPTURE(size);
        REQUIRE(!problem_of(bytes.substr(0, size)).empty());
    }
    CHECK(!problem_of(bytes + '\0').empty());
    CHECK(!problem_of(bytes + bytes).empty());
}

TEST_CASE("a damaged segment is named and does not hide the others") {
    std::string bytes = file_of(example());
    const TablePtr table = tables_of(bytes)[0];
    bytes[static_cast<std::size_t>(table->stored->data[5].segments[0].offset) + 3] += 4;
    const TablePtr damaged = tables_of(bytes)[0];
    const auto segment = damaged->stored->read_segment(5, 0);
    REQUIRE(!segment);
    CHECK(segment.error().code == ErrorCode::damaged);
    CHECK(segment.error().message ==
          "the checksum is wrong: table types, column real, row group 1 of the file");
    CHECK(damaged->stored->read_segment(4, 0));
    TextSink sink;
    TableWriter writer(sink);
    CHECK(writer.write(*damaged).error().code == ErrorCode::damaged); // damage is not copied
}

TEST_CASE("a list of tables that lies is refused, also with a right checksum") {
    const std::string bytes = file_of(example());
    const std::string list = list_of(bytes);
    CHECK(with_list(bytes, list) == bytes);
    for (std::size_t size = 0; size < list.size(); ++size)
        REQUIRE(!problem_of(with_list(bytes, list.substr(0, size))).empty());
    // Any byte may be different. Whatever is still accepted must not break anything.
    for (std::size_t at = 0; at < list.size(); ++at) {
        for (const unsigned change : {0x01U, 0x10U, 0x80U, 0xffU}) {
            std::string other = list;
            other[at] = static_cast<char>(static_cast<unsigned char>(other[at]) ^ change);
            static_cast<void>(problem_of(with_list(bytes, other)));
        }
    }
    // Rows for which there are no segments.
    std::string rows = list;
    store(rows.data() + 4 + 4 + 5, std::uint64_t{1} << 60U);
    CHECK(problem_of(with_list(bytes, rows)).contains("not enough segments"));
}

TEST_CASE("statistics that no writer gives are refused") {
    const auto column = std::make_shared<Column>(Type{TypeId::integer});
    for (const std::int32_t value : {1, 1, 1, 2, 2, 3})
        column->append_value(value);
    const std::string bytes = file_of({make_table("t", {{"x", column->type()}}, {column})});
    const std::string list = list_of(bytes);
    // Tables, name, rows, columns, name, type, different values.
    const std::size_t sampled = 4 + 5 + 8 + 4 + 5 + 3 + 8;
    const std::size_t histogram = sampled + 4;
    const std::size_t bounds = 1 + std::size_t{65} * 4;
    const std::size_t common = histogram + bounds;
    const std::size_t values = 1 + std::size_t{3} * 8;
    const std::size_t counts = common + 13;
    REQUIRE(static_cast<unsigned char>(list[histogram]) == 65);
    REQUIRE(static_cast<unsigned char>(list[common]) == 3);
    const auto problem = [&](std::size_t at, std::size_t removed, const std::string& instead) {
        std::string other = list;
        other.replace(at, removed, instead);
        return problem_of(with_list(bytes, other));
    };
    const auto number = [](std::uint32_t value) {
        std::string text;
        put(text, value);
        return text;
    };
    CHECK(problem(sampled, 4, number(6)).empty());
    // A histogram with two values, or with none for a sample that has some.
    CHECK(problem(histogram, bounds, "\x02" + number(1) + number(3)).contains("contradict"));
    CHECK(problem(histogram, bounds, std::string(1, '\0')).contains("contradict"));
    // A sample without values that has a histogram.
    const std::string none(1, '\0');
    CHECK(problem(sampled, 4 + bounds + values, std::string(6, '\0')).empty());
    CHECK(problem(common, values, none).empty());
    std::string only_bounds = number(0);
    only_bounds += list.substr(histogram, bounds);
    only_bounds += none;
    CHECK(problem(sampled, 4 + bounds + values, only_bounds).contains("contradict"));
    // More than 32 common values, a count of zero, and counts that do not fall.
    std::string many = "\x21";
    for (std::uint32_t value = 0; value < 33; ++value)
        many += number(value);
    for (std::uint32_t value = 0; value < 33; ++value)
        many += number(value < 6 ? 1 : 0);
    CHECK(problem(common, values, many).contains("most common"));
    CHECK(problem(counts, 12, number(3) + number(2) + number(0)).contains("most common"));
    CHECK(problem(counts, 12, number(2) + number(3) + number(1)).contains("most common"));
}

TEST_CASE("other files and other versions are recognised") {
    std::string bytes = file_of(example());
    CHECK(problem_of("a,b\n1,2\n3,4\n5,6\n7,8\n").ends_with("is no .qry file"));
    CHECK(problem_of("").ends_with("it is too short"));
    store(bytes.data() + 8, std::uint32_t{2});
    store(bytes.data() + 12, checksum(std::string_view(bytes).substr(0, 12)));
    CHECK(problem_of(bytes) == "the file has version 2 of the format, and this program reads version 1");
}

TEST_CASE("zone maps hold for texts that are cut") {
    const auto column = std::make_shared<Column>(Type{TypeId::varchar});
    const std::string low(100, 'b');
    const std::string high = std::string(31, 'x') + "\xc3\xbc" + "end"; // the cut would be inside of a letter
    column->append_value(std::string_view(low));
    column->append_value(std::string_view(high));
    const TablePtr table = tables_of(file_of({make_table("t", {{"x", column->type()}}, {column})}))[0];
    const StoredColumn& data = table->stored->data[0];
    CHECK(data.smallest->values<std::string_view>()[0] == std::string(32, 'b'));
    CHECK(data.largest->values<std::string_view>()[0] == std::string(31, 'x') + "\xff");
    CHECK(data.largest->values<std::string_view>()[0] > high);
}

TEST_CASE("names that the reader refuses are not written") {
    const auto column = std::make_shared<Column>(Type{TypeId::integer});
    TextSink sink;
    TableWriter writer(sink);
    const Type type{TypeId::integer};
    REQUIRE(writer.write(*make_table("t", {{"x", type}}, {column})));
    CHECK(!writer.begin_table("T", {{"x", type}}));
    CHECK(!writer.begin_table("a", {{"x", type}, {"X", type}}));
    CHECK(!writer.begin_table("a", {}));
    CHECK(!writer.begin_table("a\xff", {{"x", type}}));
}

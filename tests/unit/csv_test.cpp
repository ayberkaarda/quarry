#include "engine/common/text.hpp"
#include "engine/storage/csv.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <random>
#include <string>
#include <string_view>

using namespace quarry;
using namespace quarry::storage;

namespace {

std::string types(const CsvShape& shape) {
    std::string result;
    for (const ColumnInfo& column : shape.columns)
        result += (result.empty() ? "" : ", ") + column.name + " " + column.type.to_string();
    return result;
}

std::string rows(const Table& table) {
    std::string result;
    for (std::size_t row = 0; row < table.rows; ++row) {
        for (std::size_t index = 0; index < table.data.size(); ++index) {
            result += (index == 0 ? "" : "|") + to_text(Column::slice(table.data[index], row, 1), 0);
        }
        result += ';';
    }
    return result;
}

CsvLoad load(std::string_view text, const CsvOptions& options = {}) {
    const auto shape = inspect_csv(text, options);
    REQUIRE(shape);
    auto result = load_csv(text, *shape, "t");
    REQUIRE(result);
    return std::move(*result);
}

std::string detected(std::string_view values) {
    std::string text = "x,y\n";
    text += values;
    const auto shape = inspect_csv(text, {.delimiter = ',', .header = true});
    REQUIRE(shape);
    return shape->columns[0].type.to_string();
}

/// Everything that a load gives, as text.
std::string outcome(const Result<CsvLoad>& load) {
    if (!load)
        return load.error().message;
    std::string result = std::to_string(load->lines) + " lines, " + std::to_string(load->blank) + " blank\n" +
                         rows(*load->table);
    for (const BadRow& row : load->bad)
        result += "\n" + row.to_string();
    for (const ColumnStatistics& column : load->table->statistics->columns) {
        result += "\n" + std::to_string(column.nulls) + " " + std::to_string(column.distinct) + " " +
                  std::to_string(column.sampled);
        for (std::size_t row = 0; row < column.histogram->size(); ++row)
            result += " " + to_text(Column::slice(column.histogram, row, 1), 0);
    }
    return result;
}

} // namespace

TEST_CASE("quotes, line breaks and nulls", "[csv]") {
    const CsvLoad result =
        load("id,text\r\n1,\"a \"\"b\"\", c\"\r\n2,\"two\nlines\"\r\n3,\r\n4,\"\"\r\n5,mid\"dle");
    CHECK(result.bad.empty());
    CHECK(result.lines == 7);
    CHECK(rows(*result.table) == "1|a \"b\", c;2|two\nlines;3|NULL;4|;5|mid\"dle;");
}

TEST_CASE("many doubled quotes in one record", "[csv]") {
    const CsvLoad result = load("a,b,c,d,e\n\"1\"\"\",\"2\"\"\",\"3\"\"\",\"4\"\"\",\"5\"\"\"\n");
    CHECK(rows(*result.table) == "1\"|2\"|3\"|4\"|5\";");
}

TEST_CASE("line ends and a byte order mark", "[csv]") {
    CHECK(rows(*load("\xef\xbb\xbf"
                     "a,b\r1,2\r3,4\r")
                    .table) == "1|2;3|4;");
    CHECK(rows(*load("a,b\n1,2\n\n3,4\n\n").table) == "1|2;3|4;");
    CHECK(load("a,b\n1,2\n\n3,4\n\n").blank == 2);
    // With one column an empty line is a NULL.
    CHECK(rows(*load("a\n1\n\n2\n").table) == "1;NULL;2;");
}

TEST_CASE("types come from the sample", "[csv]") {
    CHECK(detected("1,\n-2,\n,") == "INTEGER");
    CHECK(detected("1,\n3000000000,") == "BIGINT");
    CHECK(detected("1,\n30000000000000000000,") == "DECIMAL(38,0)");
    CHECK(detected("1,\n2.25,") == "DECIMAL(18,2)");
    CHECK(detected("1234567890123456789.5,") == "DECIMAL(38,1)");
    CHECK(detected("1,\n2.5e3,") == "DOUBLE");
    CHECK(detected("007,") == "VARCHAR");
    CHECK(detected("0,\n0.5,") == "DECIMAL(18,1)");
    CHECK(detected("true,\nFALSE,") == "BOOLEAN");
    CHECK(detected("2026-12-31,") == "DATE");
    CHECK(detected("2026-12-31,\n2026-12-31 10:00,") == "TIMESTAMP");
    CHECK(detected("2026-12-31,\n1,") == "VARCHAR");
    CHECK(detected("nan,\ninf,") == "VARCHAR");
    CHECK(detected(",\n,") == "VARCHAR");
}

TEST_CASE("separator and header", "[csv]") {
    const auto shape = [](std::string_view text) {
        const auto result = inspect_csv(text);
        REQUIRE(result);
        return std::string(1, result->delimiter) + (result->header ? "h " : " ") + types(*result);
    };
    CHECK(shape("a;b\n1,5;2\n") == ";h a VARCHAR, b INTEGER");
    CHECK(shape("a\tb c\nx\ty\n") == "\th a VARCHAR, b c VARCHAR");
    CHECK(shape("a|b|c\n1|2|3\n") == "|h a INTEGER, b INTEGER, c INTEGER");
    CHECK(shape("1,x\n2,y\n") == ", column1 INTEGER, column2 VARCHAR");
    CHECK(shape("a,a\n1,2\n") == ", column1 VARCHAR, column2 VARCHAR");
    CHECK(types(*inspect_csv("a,a,\n1,2,3\n", {.delimiter = {}, .header = true})) ==
          "a INTEGER, a_2 INTEGER, column3 INTEGER");
    CHECK(inspect_csv("").error().message == "the CSV file is empty");
    CHECK(inspect_csv("\n\n").error().code == ErrorCode::damaged);
}

TEST_CASE("bad rows are reported with their line", "[csv]") {
    CsvShape shape;
    shape.header = true;
    shape.columns = {{"id", Type{TypeId::integer}},
                     {"day", Type{TypeId::date}},
                     {"price", Type::decimal(4, 2)},
                     {"note", Type{TypeId::varchar}}};
    const std::string text = "id,day,price,note\n"
                             "1,2026-10-31,1.50,\"two\nlines\"\n"
                             "2,2026-10-32,1.50,x\n"
                             "12 884,2026-10-01,1.50,x\n"
                             "4,2026-10-01,1.505,x\n"
                             "5,2026-10-01\n"
                             "6,2026-10-01,100,x\n"
                             "7,2026-10-01,1,\"x\"y\n"
                             "8,2026-10-01,1,\xff\n"
                             "9,2026-10-32,1,x\n";
    const auto result = load_csv(text, shape, "t");
    REQUIRE(result);
    CHECK(rows(*result->table) == "1|2026-10-31|1.50|two\nlines;");
    std::vector<std::string> bad;
    for (const BadRow& row : result->bad)
        bad.push_back(row.to_string());
    CHECK(
        bad ==
        std::vector<std::string>{
            "line 4, column day: October has 31 days, expected DATE (the value is '2026-10-32')",
            "line 5, column id: there is a space inside the number, expected INTEGER (the value is '12 884')",
            "line 6, column price: the number has more digits after the point than the type, expected "
            "DECIMAL(4,2) (the value is '1.505')",
            "line 7: 2 fields found, expected 4 fields",
            "line 8, column price: the number is too large for the type, expected DECIMAL(4,2) (the value is "
            "'100')",
            "line 9, column note: there is text after the closing quote (the value is 'x')",
            "line 10, column note: the text is not UTF-8, expected VARCHAR (the value is '?')",
            "line 11, column day: October has 31 days, expected DATE (the value is '2026-10-32')",
        });
    CHECK(result->lines == 11);
}

TEST_CASE("a quote that is never closed is an error", "[csv]") {
    const auto problem = [](std::string_view text) {
        const auto shape = inspect_csv(text, {.delimiter = ',', .header = true});
        REQUIRE(shape);
        const auto result = load_csv(text, *shape, "t");
        REQUIRE_FALSE(result);
        CHECK(result.error().code == ErrorCode::damaged);
        return result.error().message;
    };
    CHECK(problem("a,b\n1,x\n2,\"open\n3,y\n4,z\n") ==
          "the quote that is opened in line 3 is never closed, so the rest of the file cannot be read");
    // The record begins in line 2, but the quote is in line 4.
    CHECK(problem("a,b\n\"two\n\nlines\",\"open\n3,y\n").contains("opened in line 4 "));
    CHECK(problem("a,\"b\n1,2\n").contains("opened in line 1 "));
    CHECK(problem("a,b\n1,\"").contains("opened in line 2 "));
}

TEST_CASE("a guessed DOUBLE keeps all digits", "[csv]") {
    CHECK(detected("1e5,\n9007199254740992,") == "DOUBLE");
    CHECK(detected("1e5,\n9007199254740993,") == "VARCHAR");
    CHECK(detected("9007199254740993,\n1e5,") == "VARCHAR");
    CHECK(detected("0.10000000000000000000000000000000000000001,") == "VARCHAR");
    CHECK(detected("0.10000000000000000000000000000000000000000,") == "DOUBLE");
    CHECK(detected("-1.50e-3,\n0e7,\n0.0,\n100E+2,\n1e22,\n123.456,") == "DOUBLE");
    CHECK(detected("1e-400,") == "VARCHAR");
    CHECK(detected("1.2345678901234e-320,") == "VARCHAR");
    CHECK(detected("1.23456789012345e-300,") == "DOUBLE");
    CHECK(detected("1e400,") == "VARCHAR");
    // Without names, the first record is still data.
    const CsvLoad result = load("0.10000000000000000000000000000000000000001\n");
    CHECK(rows(*result.table) == "0.10000000000000000000000000000000000000001;");
}

TEST_CASE("values after the sample have to look like those in it", "[csv]") {
    /// The problems of `values` in a column that begins with a sample of `usual`.
    const auto problems = [](std::string_view usual, const std::vector<std::string>& values) {
        std::string text = "n,x\n";
        for (std::size_t row = 0; row < csv_sample; ++row)
            text += std::string(usual) + ",\n";
        for (const std::string& value : values)
            text += value + ",\n";
        const CsvLoad result = load(text);
        CHECK(result.table->rows + result.bad.size() == csv_sample + values.size());
        std::vector<std::string> bad;
        for (const BadRow& row : result.bad) {
            CHECK(row.to_string().ends_with("; --type n=VARCHAR keeps every value as it is"));
            bad.push_back(row.value);
        }
        return bad;
    };
    using Texts = std::vector<std::string>;
    CHECK(problems("1", {"007", " 8 ", "+9", "-5", "0", "x"}) == Texts{"007", " 8 ", "+9", "x"});
    CHECK(problems("3000000000", {"01", "7"}) == Texts{"01"});
    CHECK(problems("2.25", {"+1.5", "01.5", "1.5", ".5", "5.", "7"}) == Texts{"+1.5", "01.5", ".5", "5."});
    CHECK(problems("true", {"1", "yes", "FALSE", " true"}) == Texts{"1", "yes", " true"});
    CHECK(problems("1e5", {"9007199254740993", "2", "nan", "0.1", "01"}) ==
          Texts{"9007199254740993", "nan", "01"});
    CHECK(problems("abc", {"007", " 8 "}).empty());

    // A type that was chosen reads all of them.
    CsvShape shape;
    shape.columns = {{"i", Type{TypeId::integer}}, {"b", Type{TypeId::boolean}}, {"d", Type{TypeId::real}}};
    const auto chosen = load_csv("007,1,9007199254740993\n 8 ,yes,+1.5\n", shape, "t");
    REQUIRE(chosen);
    CHECK(rows(*chosen->table) == "7|true|9007199254740992.0;8|true|1.5;");
}

TEST_CASE("a row after the sample does not have to fit", "[csv]") {
    std::string text = "n\n";
    for (std::size_t row = 0; row < csv_sample; ++row)
        text += "1\n";
    text += "x\n2\n";
    const CsvLoad result = load(text);
    CHECK(result.table->rows == csv_sample + 1);
    REQUIRE(result.bad.size() == 1);
    CHECK(result.bad[0].line == csv_sample + 2);
}

TEST_CASE("many workers read the same as one, wherever the text is cut", "[csv]") {
    Workers workers(4);
    CsvShape shape;
    shape.columns = {{"a", Type{TypeId::integer}}, {"b", Type{TypeId::varchar}}};
    // Good records, and everything that makes it hard to see where a record begins.
    static constexpr std::array<std::string_view, 16> pieces = {"1,x\n",
                                                                "22,yy\r\n",
                                                                "3,\r",
                                                                "\n",
                                                                "4,\"two\nlines\"\n",
                                                                "5,\"a\r\n\r\nb\"\r\n",
                                                                "6,\"\"\"\n\"\n",
                                                                "7,mid\"dle\n",
                                                                "\"8\",z\n",
                                                                "x,bad\n",
                                                                "9,\"t\"ail\n",
                                                                "10,a,b\n",
                                                                "\xef\xbb\xbf",
                                                                "\"\"\"\n,\"\"\"\n",
                                                                "11,\",\"\n",
                                                                "12,\"\n1,2\n"};
    std::mt19937 random(5); // NOLINT(*-msc51-cpp)
    std::size_t unclosed = 0;
    for (int round = 0; round < 400; ++round) {
        std::string text;
        // Often without the pieces that can leave a quote open.
        const std::size_t kinds = round % 3 == 0 ? pieces.size() : pieces.size() - 1;
        for (std::size_t count = random() % 60; count > 0; --count)
            text += pieces[random() % kinds];
        shape.header = random() % 2 == 0;
        shape.columns[0].type = Type{shape.header ? TypeId::varchar : TypeId::integer};
        const std::string expected = outcome(load_csv(text, shape, "t"));
        unclosed += expected.contains("never closed") ? 1 : 0;
        for (const std::size_t part : {1U, 2U, 7U, 40U, 300U}) {
            INFO(text << "in parts of " << part);
            REQUIRE(outcome(load_csv(text, shape, "t", {.work = {&workers, {}}, .part_bytes = part})) ==
                    expected);
            REQUIRE(outcome(load_csv(text, shape, "t", {.work = {}, .part_bytes = part})) == expected);
        }
    }
    CHECK(unclosed > 10);
    CHECK(unclosed < 200);
}

TEST_CASE("a load can be cancelled at every place", "[csv]") {
    Workers workers(3);
    std::string text = "a,b\n";
    for (int row = 0; row < 9'000; ++row)
        text += std::to_string(row) + ",\"some text\"\n";
    const auto shape = inspect_csv(text);
    REQUIRE(shape);
    const CancelToken cancel;
    std::size_t stopped = 0;
    for (std::int64_t allowed = 0;; ++allowed) {
        cancel.reset();
        cancel.cancel_after(allowed);
        const auto result = load_csv(text, *shape, "t", {.work = {&workers, cancel}, .part_bytes = 20'000});
        if (result) {
            CHECK(result->table->rows == 9'000);
            break;
        }
        CHECK(result.error().code == ErrorCode::cancelled);
        CHECK(cancel.late_questions() <= workers.count());
        ++stopped;
    }
    CHECK(stopped > 20);
}

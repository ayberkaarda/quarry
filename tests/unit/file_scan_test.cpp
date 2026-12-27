// Queries over a table in a file have to give what they give over the same table in
// memory, whatever is skipped: the same rows in the same order, and the same errors.
#include "engine/api/database.hpp"
#include "engine/common/text.hpp"
#include "engine/storage/table_file.hpp"
#include "random_values.hpp"

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <format>
#include <string>
#include <vector>

using namespace quarry;
using namespace quarry::test;

namespace {

class TextSink : public storage::ByteSink {
  public:
    Result<void> write(std::string_view bytes) override {
        text += bytes;
        return {};
    }
    std::string text;
};

storage::TablePtr stored(const storage::Table& table) {
    TextSink file;
    storage::TableWriter writer(file);
    REQUIRE(writer.write(table));
    REQUIRE(writer.finish());
    const auto tables = storage::open_tables(storage::memory_source(std::move(file.text)));
    REQUIRE(tables);
    return tables->front();
}

std::string answer(const Database& database, const std::string& sql) {
    auto result = Connection(database).query(sql);
    if (!result)
        return "error: " + result.error().message;
    std::string text;
    while (const auto chunk = result->next()) {
        for (std::size_t row = 0; row < chunk->size; ++row) {
            for (const Vector& column : chunk->columns)
                text += to_text(column, row) + "|";
            text += '\n';
        }
    }
    return text;
}

/// `as_written` keeps the conditions in their order, also behind some that can fail.
Database with(storage::TablePtr table, std::size_t vector_size = default_vector_size,
              bool as_written = false) {
    Database database({.vector_size = vector_size, .rules = {.move_conditions = !as_written}});
    const auto created = database.create(std::move(table));
    REQUIRE(created);
    return database;
}

struct ColumnKind {
    const char* name;
    Type type;
    std::vector<const char*> constants;
};
const std::array<ColumnKind, 6> columns = {{
    {"a", Type{TypeId::bigint}, {"-5", "0", "1", "9223372036854775807", "2.5", "NULL", "1 + 2"}},
    {"p", Type::decimal(4, 1), {"0", "1.0", "-999.9", "999.95", "1e3", "NULL", "12"}},
    {"d",
     Type{TypeId::date},
     {"DATE '0001-01-01'", "'2026-12-26'", "TIMESTAMP '9999-12-31 01:00:00'", "NULL",
      "DATE '1999-01-31' + INTERVAL '1' MONTH"}},
    {"r",
     Type{TypeId::real},
     {"0", "-0.0", "CAST('nan' AS DOUBLE)", "CAST('-inf' AS DOUBLE)", "1e308", "NULL"}},
    {"s", Type{TypeId::varchar}, {"''", "'a'", "'radio'", "'\xc3\xbc'", "'z'", "NULL", "'aa' || 'b'"}},
    {"f", Type{TypeId::boolean}, {"true", "false", "NULL"}},
}};

class Queries {
  public:
    explicit Queries(Random& random) : random_(random) {}

    std::string conditions() {
        std::string text = condition(2);
        for (std::size_t more = below(3); more > 0; --more)
            text += " AND " + condition(2);
        return text;
    }

  private:
    std::size_t below(std::size_t limit) { return static_cast<std::size_t>(random_() % limit); }

    std::string condition(int depth) {
        static constexpr std::array signs = {"=", "<>", "<", "<=", ">", ">="};
        const ColumnKind& column = columns[below(columns.size())];
        const auto constant = [&] { return column.constants[below(column.constants.size())]; };
        const char* const sign = signs[below(signs.size())];
        switch (below(depth > 0 ? 11 : 8)) {
        case 0:
        case 1:
            return std::format("{} {} {}", column.name, sign, constant());
        case 2:
            return std::format("{} {} {}", constant(), sign, column.name);
        case 3:
            return std::format("{} BETWEEN {} AND {}", column.name, constant(), constant());
        case 4:
            return std::format("{} {}IN ({}, {})", column.name, below(2) == 0 ? "NOT " : "", constant(),
                               constant());
        case 5:
            return std::format("{} IS {}NULL", column.name, below(2) == 0 ? "NOT " : "");
        case 6:
            return below(2) == 0 ? "s LIKE '%a%'" : "f";
        case 7: // can fail, or needs two columns
            return below(2) == 0 ? std::format("100 / (a % 4) {} 3", sign) : std::format("a {} p", sign);
        case 8:
            return "NOT (" + condition(depth - 1) + ")";
        case 9:
            return "(" + condition(depth - 1) + " OR " + condition(depth - 1) + ")";
        default:
            return "(" + condition(depth - 1) + " AND " + condition(depth - 1) + ")";
        }
    }

    Random& random_;
};

storage::TablePtr random_table(Random& random, std::size_t rows) {
    auto table = std::make_shared<storage::Table>();
    table->name = "t";
    table->rows = rows;
    auto ids = std::make_shared<Column>(Type{TypeId::bigint});
    for (std::size_t row = 0; row < rows; ++row)
        ids->append_value(static_cast<std::int64_t>(row));
    table->columns.push_back({"id", ids->type()});
    table->data.push_back(std::move(ids));
    for (const ColumnKind& column : columns) {
        const Shape shape = all_shapes[random() % all_shapes.size()];
        const Nulls nulls = all_nulls[random() % all_nulls.size()];
        table->columns.push_back({column.name, column.type});
        table->data.push_back(random_column(random, column.type, shape, nulls, rows));
    }
    return table;
}

} // namespace

TEST_CASE("small tables in a file answer like tables in memory") {
    Random random(2026);
    Queries queries(random);
    std::size_t errors = 0;
    std::size_t skipped = 0;
    for (int round = 0; round < 600; ++round) {
        const storage::TablePtr table = random_table(random, 1 + random() % 40);
        const Database memory = with(table, default_vector_size, true);
        const Database file = with(stored(*table), default_vector_size, true);
        for (int number = 0; number < 12; ++number) {
            const std::string conditions = queries.conditions();
            const std::string sql = "SELECT id, s, a FROM t WHERE " + conditions;
            CAPTURE(round, sql);
            const std::string expected = answer(memory, sql);
            REQUIRE(answer(file, sql) == expected);
            errors += expected.starts_with("error") ? 1 : 0;
            const auto traced = Connection(file).query("EXPLAIN ANALYZE " + sql);
            if (traced && traced->steps().back().trace.file)
                skipped += traced->steps().back().trace.file->groups_skipped;
        }
    }
    CHECK(errors > 100);
    CHECK(errors < 4'000);
    CHECK(skipped > 1'000);
}

TEST_CASE("tables with several row groups answer like tables in memory") {
    Random random(31);
    Queries queries(random);
    for (int round = 0; round < 4; ++round) {
        const storage::TablePtr table = random_table(random, storage::group_rows * 2 + 5'000);
        const storage::TablePtr in_file = stored(*table);
        for (const std::size_t vector_size : {default_vector_size, std::size_t{1'000}}) {
            const Database memory = with(table, vector_size, true);
            const Database file = with(in_file, vector_size, true);
            for (int number = 0; number < 12; ++number) {
                const std::string conditions = queries.conditions();
                CAPTURE(round, vector_size, conditions);
                const std::string sums =
                    "SELECT count(*), sum(id), min(s), max(r) FROM t WHERE " + conditions;
                const std::string expected = answer(memory, sums);
                const std::string actual = answer(file, sums);
                // Which of several errors comes first can depend on where a chunk ends.
                REQUIRE((expected.starts_with("error") ? actual.starts_with("error") : actual == expected));
                if (!expected.starts_with("error")) {
                    const std::string first =
                        "SELECT id, d FROM t WHERE " + conditions + " LIMIT 5 OFFSET 100";
                    REQUIRE(answer(file, first) == answer(memory, first));
                }
            }
        }
    }
}

TEST_CASE("zone maps skip row groups and only the needed columns are read") {
    static constexpr std::size_t rows = storage::group_rows * 4;
    const auto table = std::make_shared<storage::Table>();
    table->name = "t";
    table->rows = rows;
    const auto id = std::make_shared<Column>(Type{TypeId::bigint});
    const auto kind = std::make_shared<Column>(Type{TypeId::varchar});
    const auto other = std::make_shared<Column>(Type{TypeId::real});
    Random random(1);
    for (std::size_t row = 0; row < rows; ++row) {
        id->append_value(static_cast<std::int64_t>(row));
        kind->append_value(std::string_view(row % 3 == 0 ? "a" : "c"));
        other->append_value(static_cast<double>(random()));
    }
    table->columns = {{"id", id->type()}, {"kind", kind->type()}, {"other", other->type()}};
    table->data = {id, kind, other};
    const Database file = with(stored(*table));
    const auto scan = [&](const std::string& sql) {
        auto result = Connection(file).query("EXPLAIN ANALYZE " + sql);
        REQUIRE(result);
        const auto& trace = result->steps().back().trace;
        REQUIRE(trace.file);
        return std::pair(trace.rows, *trace.file);
    };

    auto [read, trace] = scan("SELECT sum(other) FROM t WHERE id >= 400000");
    CHECK(read == storage::group_rows);
    CHECK(trace.groups_read == 1);
    CHECK(trace.groups_skipped == 3);
    CHECK(trace.segments_read == 2);
    CHECK(trace.segments_skipped == 6);
    CHECK(trace.bytes_read > 0);

    // Between the smallest and the largest value, but not in the dictionary.
    std::tie(read, trace) = scan("SELECT sum(other) FROM t WHERE kind = 'b'");
    CHECK(read == 0);
    CHECK(trace.groups_skipped == 0);
    CHECK(trace.segments_read == 4);
    CHECK(trace.segments_skipped == 4);

    std::tie(read, trace) = scan("SELECT count(*) FROM t");
    CHECK(read == rows);
    CHECK(trace.segments_read == 0);

    std::tie(read, trace) = scan("SELECT id FROM t LIMIT 10");
    CHECK(read == default_vector_size);
    CHECK(trace.segments_read == 1);

    // The division would fail for the row with the id 7, so nothing in front of it may be skipped.
    const Database written = with(stored(*table), default_vector_size, true);
    CHECK(answer(written, "SELECT id FROM t WHERE 1 / (id - 7) > 5 AND id < 0").starts_with("error"));
    CHECK(answer(written, "SELECT id FROM t WHERE id < 0 AND 1 / (id - 7) > 5").empty());
}

TEST_CASE("a filter over a file is complete if the rest of the file is known to have nothing") {
    const Database made({.threads = 1});
    Connection connection(made);
    // The first row group has nothing but Inland, and the end of the second one has all of the others.
    REQUIRE(connection.run("create table d as select 0 as n union all select 1 union all select 2 union all "
                           "select 3 union all select 4 union all select 5 union all select 6 union all "
                           "select 7 union all select 8 union all select 9;"
                           "create table t as select n, case when n < 122900 then 'Inland' else 'Coast' end "
                           "as region from (select a.n + 10 * b.n + 100 * c.n + 1000 * d.n + 10000 * e.n + "
                           "100000 * f.n as n from d a, d b, d c, d, d e, d f where f.n < 2) x "
                           "where n < 122908 order by n",
                           [](const QueryResult&) {}));
    const auto table = made.catalogue().find("t");
    REQUIRE(table);
    Database database({.threads = 1, .document = true});
    REQUIRE(database.create(stored(*table)));
    const auto ending = [&](const std::string& sql) {
        const auto result = Connection(database).query(sql);
        REQUIRE(result);
        const std::string document = result->document().value_or("");
        const std::size_t filter = document.find("\"operation\":\"filter\"");
        REQUIRE(filter != std::string::npos);
        const std::size_t begin = document.find("\"ending\":\"", filter);
        REQUIRE(begin != std::string::npos);
        return document.substr(begin + 10, document.find('"', begin + 10) - begin - 10);
    };
    CHECK(ending("select n from t where region = 'Coast' limit 3") == "complete");
    // Here the second row group could have more, and nobody has looked at it.
    CHECK(ending("select n from t where region = 'Inland' limit 3") == "stopped");
    CHECK(ending("select n from t where n % 2 = 0 limit 3") == "stopped");
}

TEST_CASE("steps of a query are measured if somebody wants to know") {
    const Database database({.trace = true});
    Connection connection(database);
    REQUIRE(connection.query("CREATE TABLE t AS SELECT 1 AS x UNION ALL SELECT 2 UNION ALL SELECT 3"));
    const auto result = connection.query("SELECT x + 1 FROM t WHERE x > 1 LIMIT 1");
    REQUIRE(result);
    std::string text;
    for (const TracedStep& step : result->steps())
        text += std::format("{}{}: {}\n", std::string(step.depth, ' '), step.text, step.trace.rows);
    CHECK(text == "limit 1: 1\n project x + 1: 1\n  filter x > 1: 2\n   scan t: x: 3\n");
    CHECK(Connection(Database()).query("SELECT 1")->steps().empty());
}

TEST_CASE("a damaged segment stops only the queries that need it") {
    const auto table = random_table(*std::make_unique<Random>(5), 100);
    TextSink file;
    storage::TableWriter writer(file);
    REQUIRE(writer.write(*table));
    REQUIRE(writer.finish());
    ++file.text[storage::header_size]; // the first byte of the column id
    const auto tables = storage::open_tables(storage::memory_source(file.text, "music.qry"));
    REQUIRE(tables);
    const Database database = with(tables->front());
    CHECK(answer(database, "SELECT sum(id) FROM t") ==
          "error: the checksum is wrong: table t, column id, row group 1 of music.qry");
    CHECK(answer(database, "SELECT count(a) FROM t").ends_with("|\n"));
}

TEST_CASE("the deepest conditions run over a file") {
    Random random(3);
    const Database file = with(stored(*random_table(random, 50)));
    const auto repeat = [](std::string_view text, int count) {
        std::string result;
        for (int index = 0; index < count; ++index)
            result += text;
        return result;
    };
    const std::string query = "EXPLAIN ANALYZE SELECT id FROM t WHERE ";
    for (const std::string& conditions :
         {"id = 1" + repeat(" OR id = 1", 490), "id = 1" + repeat(" AND id = 1", 490),
          "id = 1" + repeat(" OR (id = 1 AND a = 1)", 200), "f" + repeat(" IS NULL", 490),
          repeat("NOT ", 90) + "f", "id + 1" + repeat(" + 1", 480) + " > 3"}) {
        const auto result = Connection(file).query(query + conditions);
        INFO((result ? "" : result.error().message));
        CHECK(result);
    }
}

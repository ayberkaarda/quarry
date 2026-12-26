#include "engine/sql/parser.hpp"
#include "engine/sql/print.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <string>
#include <string_view>
#include <tuple>

using quarry::ErrorCode;
using quarry::sql::parse_one;

namespace {

/// The tree as text. It also has to be read back as the same tree.
std::string tree(std::string_view text) {
    const auto statement = parse_one(text);
    if (!statement)
        return "error: " + statement.error().message;
    std::string printed = print(*statement);
    const auto again = parse_one(printed);
    INFO(printed);
    REQUIRE(again);
    CHECK(print(*again) == printed);
    return printed;
}

std::string value(std::string_view text) {
    const std::string printed = tree("select " + std::string(text));
    return printed.starts_with("SELECT ") ? printed.substr(7) : printed;
}

quarry::Error error(std::string_view text) {
    const auto statement = parse_one(text);
    INFO(text);
    REQUIRE_FALSE(statement);
    return statement.error();
}

} // namespace

TEST_CASE("operators bind as in the standard", "[parser]") {
    CHECK(value("1 + 2 * 3 - 4") == "((1 + (2 * 3)) - 4)");
    CHECK(value("a or b and not c = d") == R"(("a" OR ("b" AND (NOT ("c" = "d")))))");
    CHECK(value("not a is null") == R"((NOT ("a" IS NULL)))");
    CHECK(value("a between 1 and 2 and b") == R"((("a" BETWEEN 1 AND 2) AND "b"))");
    CHECK(value("a not between b + 1 and c or d") == R"((("a" NOT BETWEEN ("b" + 1) AND "c") OR "d"))");
    CHECK(value("a + 1 in (1, 2)") == R"((("a" + 1) IN (1, 2)))");
    CHECK(value("a || b like 'x%' and c") == R"(((("a" || "b") LIKE 'x%') AND "c"))");
    CHECK(value("a < b + c") == R"(("a" < ("b" + "c")))");
    CHECK(value("- a * b") == R"(((- "a") * "b"))");
    CHECK(value("a - -5") == R"(("a" - (-5)))");
    CHECK(value("- - 5") == "(- (-5))");
    CHECK(value("-9223372036854775808") == "(-9223372036854775808)");
    CHECK(value("a::date - 1") == R"((CAST("a" AS "date") - 1))");
    CHECK(value("a != 1") == R"(("a" <> 1))");
    CHECK(value("not exists (select 1) and a") == R"(((NOT EXISTS (SELECT 1)) AND "a"))");
}

TEST_CASE("values and functions", "[parser]") {
    CHECK(value("'it''s', \"A \"\"b\"\"\", ABC") == R"('it''s', "A ""b""", "abc")");
    CHECK(value(".5, 1., 1.5e-3, 007") == ".5, 1., 1.5e-3, 007");
    CHECK(value("date '1995-01-01', timestamp '1995-01-01 10:00'") ==
          R"(CAST('1995-01-01' AS "date"), CAST('1995-01-01 10:00' AS "timestamp"))");
    CHECK(value("interval '3' month, interval 3 months, interval '-3 days'") ==
          "INTERVAL '3' MONTH, INTERVAL '3' MONTH, INTERVAL '-3' DAY");
    CHECK(value("extract(year from d)") == R"(EXTRACT(YEAR FROM "d"))");
    CHECK(value("substring(a from 1 for 2), substring(a, 2)") ==
          R"(substring("a", 1, 2), substring("a", 2))");
    CHECK(value("count(*), count(distinct a), sum(all a)") == R"(count(*), count(DISTINCT "a"), sum("a"))");
    CHECK(value("case when a then 1 end, case a when 1 then 2 else 3 end") ==
          R"(CASE WHEN "a" THEN 1 END, CASE "a" WHEN 1 THEN 2 ELSE 3 END)");
    CHECK(value("cast(a as decimal(15, 2)), cast(a as double precision)") ==
          R"(CAST("a" AS "decimal"(15, 2)), CAST("a" AS "double"))");
    // These are names here, because nothing that belongs to a value follows.
    CHECK(value("date, interval, extract") == R"("date", "interval", "extract")");
}

TEST_CASE("queries", "[parser]") {
    CHECK(tree("select a x, t.*, * from t as u, (select 1) v (w) where a group by 1, 2 having b order by 1 "
               "desc, "
               "2 nulls first limit 3 offset 4;") ==
          R"(SELECT "a" AS "x", "t".*, * FROM "t" AS "u", (SELECT 1) AS "v" ("w") WHERE "a" GROUP BY 1, 2 )"
          R"(HAVING "b" ORDER BY 1 DESC, 2 NULLS FIRST LIMIT 3 OFFSET 4)");
    CHECK(
        tree("select 1 from a left outer join b on x = y join c using (z) cross join d") ==
        R"(SELECT 1 FROM ((("a" LEFT JOIN "b" ON ("x" = "y")) INNER JOIN "c" USING ("z")) CROSS JOIN "d"))");
    CHECK(tree("select 1 from a join (b join c on 1) on 2") ==
          R"(SELECT 1 FROM ("a" INNER JOIN ("b" INNER JOIN "c" ON 1) ON 2))");
    CHECK(
        tree("with a as (select 1), b (c) as (select 2) select 1 union all (select 2 union all select 3) "
             "limit 1") ==
        R"(WITH "a" AS (SELECT 1), "b" ("c") AS (SELECT 2) SELECT 1 UNION ALL SELECT 2 UNION ALL SELECT 3 LIMIT 1)");
    CHECK(tree("select 1 from ((select 2) a join b on 1)") ==
          R"(SELECT 1 FROM ((SELECT 2) AS "a" INNER JOIN "b" ON 1))");
    CHECK(tree("select 1 from (((select 2) a) join ((select 3) union all (select 4)) b on 1)") ==
          R"(SELECT 1 FROM ((SELECT 2) AS "a" INNER JOIN (SELECT 3 UNION ALL SELECT 4) AS "b" ON 1))");
    CHECK(tree("select /* two\nlines */ 1 -- the end") == "SELECT 1");
}

TEST_CASE("statements", "[parser]") {
    CHECK(tree("create table t (a integer, b decimal(4,1))") ==
          R"(CREATE TABLE "t" ("a" "integer", "b" "decimal"(4, 1)))");
    CHECK(tree("create table t as select 1") == R"(CREATE TABLE "t" AS SELECT 1)");
    CHECK(tree("drop table if exists t") == R"(DROP TABLE IF EXISTS "t")");
    CHECK(tree("copy t from 'a''b.csv' (header, delimiter '|')") ==
          R"(COPY "t" FROM 'a''b.csv' (FORMAT CSV, HEADER TRUE, DELIMITER '|'))");
    CHECK(tree("copy t from 'a.csv'") ==
          R"(COPY "t" FROM 'a.csv' (FORMAT CSV, HEADER FALSE, DELIMITER ','))");
    CHECK(tree("explain analyze select 1") == "EXPLAIN ANALYZE SELECT 1");
    CHECK(tree("explain (analyze) select 1") == "EXPLAIN ANALYZE SELECT 1");
    CHECK(tree("explain (format text) select 1") == "EXPLAIN SELECT 1");
    CHECK(tree("explain (format json, analyze) select 1") == "EXPLAIN (ANALYZE, FORMAT JSON) SELECT 1");
    CHECK(tree("explain (orders) select 1") == "EXPLAIN (ORDERS) SELECT 1");
    CHECK(tree("explain (select 1)") == "EXPLAIN SELECT 1");
    CHECK(quarry::sql::parse("select 1;; select 2;").value().size() == 2);
    CHECK(quarry::sql::parse(" -- nothing").value().empty());
}

TEST_CASE("mistakes are named with their place", "[parser]") {
    const auto [text, message, begin, end] = GENERATE(table<std::string, std::string, unsigned, unsigned>({
        {"select", "expected a value, found the end of the query", 6, 6},
        {"select 1 from", "expected a table name or a subquery, found the end of the query", 13, 13},
        {"select (1", "expected ), found the end of the query", 9, 9},
        {"select 1 limt 5", "expected a semicolon, found 5", 14, 15},
        {"selct 1", "expected SELECT, WITH, CREATE TABLE, DROP TABLE, COPY or EXPLAIN, found SELCT", 0, 5},
        {"select 'abc", "this text has no closing quote", 7, 8},
        {"select 1 /* x", "this comment has no end", 9, 11},
        {"select 1a", "1a is no number", 7, 9},
        {"select ?", "unexpected character ?", 7, 8},
        {"select 1 from t join u", "expected ON or USING, found the end of the query", 22, 22},
        {"select a from t where order by 1", "expected a value, found ORDER", 22, 27},
        {"select a as from t", "expected a name after AS, found FROM", 12, 16},
        {"select case end", "expected a value, found END", 12, 15},
        {"select interval '3 parsecs'", "expected YEAR, MONTH, DAY, HOUR, MINUTE or SECOND, found PARSECS",
         16, 27},
    }));
    const auto found = error(text);
    CHECK(found.code == ErrorCode::syntax);
    CHECK(found.message == message);
    CHECK(found.where == quarry::SourceRange{begin, end});
}

TEST_CASE("SQL that is not available is called that", "[parser]") {
    const auto [text, message] = GENERATE(table<std::string, std::string>({
        {"update t set a = 1", "UPDATE is not supported"},
        {"insert into t values (1)", "INSERT is not supported"},
        {"create index i on t (a)", "CREATE INDEX is not supported"},
        {"create table t (a integer primary key)", "a constraint of a column is not supported"},
        {"select 1 union select 2", "UNION without ALL is not supported"},
        {"select 1 intersect select 2", "INTERSECT is not supported"},
        {"select sum(a) over () from t", "OVER is not supported"},
        {"select sum(a) filter (where b) from t", "FILTER is not supported"},
        {"select a from t natural join u", "NATURAL is not supported"},
        {"select a from t fetch first 3 rows only", "FETCH is not supported"},
        {"select a group by rollup (a)", "ROLLUP is not supported"},
        {"select a from f(1)", "a function after FROM is not supported"},
        {"select (1, 2)", "a row of several values is not supported"},
        {"select a is true", "IS TRUE is not supported"},
        {"select distinct on (a) b", "DISTINCT ON is not supported"},
        {"with recursive a as (select 1) select 1", "WITH RECURSIVE is not supported"},
        {"copy t to 'x'", "COPY ... TO is not supported"},
    }));
    const auto found = error(text);
    CHECK(found.code == ErrorCode::unsupported);
    CHECK(found.message == message);
    CHECK(found.where);
}

TEST_CASE("a query has to be UTF-8", "[parser]") {
    for (const std::string text :
         {"select 'a\xff'", "select 1 as \"a\xc3\"", "select 1 -- \xe2\x82", "select \xf0"}) {
        const auto wrong = error(text);
        CHECK(wrong.code == ErrorCode::syntax);
        CHECK(wrong.message == "the query is not UTF-8 here");
        REQUIRE(wrong.where);
        CHECK(static_cast<unsigned char>(text[wrong.where->begin]) >= 0x80);
        CHECK(wrong.where->end == wrong.where->begin + 1);
    }
    CHECK(parse_one("select '\xe2\x82\xac' as \"\xc3\xa9\""));
}

TEST_CASE("limits end in an error and not in a full stack", "[parser]") {
    const auto repeat = [](std::string_view part, int count) {
        std::string text;
        for (int index = 0; index < count; ++index)
            text += part;
        return text;
    };
    for (const std::string& text : {
             "select " + repeat("(", 100'000) + "1",
             "select " + repeat("- ", 100'000) + "1",
             "select " + repeat("not ", 100'000) + "1",
             "select " + repeat("case when ", 50'000) + "1",
             "select 1" + repeat(" + 1", 100'000),
             "select 1" + repeat("::int", 100'000),
             "select 1" + repeat(" is null", 100'000),
             "select 1 from " + repeat("(", 100'000) + "t",
             "select 1 from " + repeat("(select 1 from ", 50'000) + "t",
             "select 1 from t" + repeat(", t", 100'000),
             "select 1 from t" + repeat(" cross join t", 50'000),
             repeat(" ", 2'000'000),
         }) {
        INFO(text.substr(0, 40));
        CHECK(error(text).code == ErrorCode::limit);
    }
    CHECK(parse_one("select 1" + repeat(" + 1", 499)));
    CHECK(error("select 1" + repeat(" + 1", 500)).code == ErrorCode::limit);
    // The query and the whole expression are two of the hundred levels.
    CHECK(parse_one("select " + repeat("(", 98) + "1" + repeat(")", 98)));
    CHECK(error("select " + repeat("(", 99) + "1" + repeat(")", 99)).code == ErrorCode::limit);
}

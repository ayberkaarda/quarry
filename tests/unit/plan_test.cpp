// What the rules of the planner may move, and that the best rows of a long sort stay.
#include "engine/api/database.hpp"
#include "engine/bind/binder.hpp"
#include "engine/common/text.hpp"
#include "engine/opt/failure.hpp"
#include "engine/sql/parser.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>

using namespace quarry;

namespace {

bool can_fail(const std::string& expression) {
    const Database database;
    Connection connection(database);
    REQUIRE(
        connection.query("create table t (i integer, b bigint, d decimal(5,2), w decimal(38,0), f double, "
                         "s varchar, day date, o boolean)"));
    const std::string text = "select " + expression + " from t";
    const auto statement = sql::parse_one(text);
    REQUIRE(statement);
    const auto plan = bind::bind_query(*std::get<sql::QueryPtr>(statement->node), text, database.catalogue());
    INFO((plan ? "" : plan.error().message));
    REQUIRE(plan);
    const auto* project = std::get_if<bind::Project>(&(*plan)->node);
    REQUIRE(project != nullptr);
    return opt::can_fail(project->expressions[0]);
}

} // namespace

TEST_CASE("which expressions can fail", "[opt]") {
    for (const char* const safe : {"i",
                                   "i = 3",
                                   "i = b",
                                   "i = d",
                                   "d = 1.234",
                                   "f > i",
                                   "d + d",
                                   "d * d",
                                   "d * 2 + 0.05",
                                   "-d",
                                   "i + 0.5",
                                   "20 + 10",
                                   "s like 'a%'",
                                   "s = 'a'",
                                   "s || i",
                                   "upper(s)",
                                   "day < '2026-12-31'",
                                   "o and i > 3",
                                   "i in (1, 2, null)",
                                   "case when o then i else b end",
                                   "i / 2",
                                   "i % 7",
                                   "f * f",
                                   "cast(i as double)",
                                   "cast(i as bigint) + 1",
                                   "coalesce(i, 0)",
                                   "extract(year from day) = 1998",
                                   "i between 1 and 2",
                                   "cast(d as integer)",
                                   "abs(d)"}) {
        INFO(safe);
        CHECK_FALSE(can_fail(safe));
    }
    for (const char* const unsafe : {"i + 1",
                                     "i * i",
                                     "b + b",
                                     "-i",
                                     "abs(i)",
                                     "i / b",
                                     "i % b",
                                     "i / 0",
                                     "i / nullif(b, 0)",
                                     "w + w",
                                     "w * w",
                                     "cast(s as integer)",
                                     "cast(b as integer)",
                                     "cast(f as integer)",
                                     "cast(i as decimal(5,2))",
                                     "day + i",
                                     "day + interval '1' month",
                                     "o and i + 1 > 3",
                                     "case when o then i + 1 else 0 end",
                                     "s || (i + 1)",
                                     "cast('x' as integer)"}) {
        INFO(unsafe);
        CHECK(can_fail(unsafe));
    }
}

TEST_CASE("a condition that would get too large stays where it is", "[plan]") {
    std::string sum = "a";
    std::string conditions = "a = 1";
    for (int index = 0; index < 300; ++index) {
        sum += " + a";
        conditions += std::format(" or a between a and {}", index);
    }
    for (const std::string& query :
         {std::format("select x from (select {} as x from t) as q where x = x", sum),
          std::format("select x from (select {0} as x from t group by {0}) as q where x = x", sum),
          std::format("select a from (select a from t union all select a from t) as q where {}",
                      conditions)}) {
        for (const bool rules : {true, false}) {
            const Database database({.rules = {.move_conditions = rules}});
            Connection connection(database);
            REQUIRE(connection.query("create table t as select 1 as a"));
            CHECK(connection.query(query));
        }
    }
}

TEST_CASE("a long sort with a limit keeps the first rows in their order", "[exec]") {
    std::string numbers = "with d as (select 0 as x";
    for (int digit = 1; digit < 10; ++digit)
        numbers += std::format(" union all select {}", digit);
    numbers += ") select a.x + 10 * b.x + 100 * c.x + 1000 * d.x + 10000 * e.x as n, cast(a.x + 10 * c.x as "
               "varchar) as s from d as a, d as b, d as c, d, (select x from d where x < 5) as e";
    for (const std::size_t vector_size : {std::size_t{3}, default_vector_size}) {
        const auto rows = [&](const opt::Rules& rules, const std::string& query) {
            const Database database({.vector_size = vector_size, .rules = rules});
            Connection connection(database);
            REQUIRE(connection.query("create table t as " + numbers));
            auto result = connection.query(query);
            REQUIRE(result);
            std::string text;
            while (const auto chunk = result->next()) {
                for (std::size_t row = 0; row < chunk->size; ++row)
                    text += to_text(chunk->columns[0], row) + " ";
            }
            return text;
        };
        for (const char* const query :
             {"select n from t order by s limit 7 offset 100",
              "select n from t order by n % 7 desc, s limit 9000", "select n from t order by n % 2 limit 3",
              "select n from t order by n limit 0"}) {
            INFO(query);
            CHECK(rows({}, query) == rows({.top_rows = false}, query));
        }
    }
}

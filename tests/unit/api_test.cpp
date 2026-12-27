#include "engine/api/database.hpp"
#include "engine/common/text.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <format>
#include <limits>
#include <string>

using namespace quarry;

namespace {

std::string repeat(std::string_view text, std::size_t count) {
    std::string result;
    for (std::size_t index = 0; index < count; ++index)
        result += text;
    return result;
}

} // namespace

TEST_CASE("a result comes in chunks", "[api]") {
    const Database database({.vector_size = 2});
    Connection connection(database);
    std::vector<std::string> messages;
    REQUIRE(connection.run("create table t as select 1 a union all select 2 union all select null; "
                           "create table u (x integer); drop table u;",
                           [&](const QueryResult& result) { messages.push_back(result.message()); }));
    CHECK(messages ==
          std::vector<std::string>{"table t created with 3 rows", "table u created", "table u dropped"});

    auto result = connection.query("select a, a * 1.5 b from t order by a desc");
    REQUIRE(result);
    CHECK(result->has_rows());
    CHECK(result->rows() == 3);
    CHECK(result->columns() ==
          std::vector<ColumnInfo>{{"a", Type{TypeId::integer}}, {"b", Type::decimal(12, 1)}});
    auto chunk = result->next();
    REQUIRE(chunk);
    CHECK(chunk->size == 2);
    CHECK(to_text(chunk->columns[1], 0) == "3.0");
    chunk = result->next();
    REQUIRE(chunk);
    CHECK(chunk->size == 1);
    CHECK_FALSE(chunk->columns[0].is_valid(0));
    CHECK_FALSE(result->next());
}

TEST_CASE("a result keeps its rows when the table is dropped", "[api]") {
    const Database database;
    Connection connection(database);
    REQUIRE(connection.query("create table t as select 'a text' x"));
    auto result = connection.query("select x from t");
    REQUIRE(connection.query("drop table t"));
    REQUIRE(result);
    CHECK(to_text(result->next()->columns[0], 0) == "a text");
}

TEST_CASE("a result that is too large is stopped", "[api]") {
    const Database database({.max_result_rows = 2});
    Connection connection(database);
    REQUIRE(connection.query("create table t as select 1 a union all select 2 union all select 3"));
    CHECK(connection.query("select a from t").error().code == ErrorCode::limit);
    CHECK(connection.query("select a from t limit 2")->rows() == 2);
}

TEST_CASE("nothing runs if a later statement is no SQL", "[api]") {
    const Database database;
    Connection connection(database);
    int count = 0;
    CHECK_FALSE(connection.run("create table t (a integer); selec 1", [&](const QueryResult&) { ++count; }));
    CHECK(count == 0);
    CHECK(database.catalogue().tables().empty());
}

TEST_CASE("a cast that fails while the query runs names its place", "[api]") {
    const Database database;
    Connection connection(database);
    const std::string query = "select 1, cast('abc' as integer)";
    const auto result = connection.query(query);
    REQUIRE_FALSE(result);
    CHECK(result.error().code == ErrorCode::conversion);
    REQUIRE(result.error().where);
    CHECK(query.substr(result.error().where->begin) == "cast('abc' as integer)");
    CHECK(result.error().where->end == query.size());
}

TEST_CASE("the time to bind a list grows with its length only", "[api]") {
    const Database database;
    Connection connection(database);
    REQUIRE(connection.query("create table t as select 1 a"));
    const auto list = [](std::string_view begin, std::string_view end) {
        std::string result;
        for (int number = 1; number <= 1'000; ++number) {
            result += number == 1 ? "" : ",";
            result += begin;
            result += repeat("a+", 200) + std::to_string(number);
            result += end;
        }
        return result;
    };
    // LIMIT 0 computes nothing, so this is the time to read and bind.
    const auto time = [&](const std::string& query) {
        const auto begin = std::chrono::steady_clock::now();
        const auto result = connection.query(query + " limit 0");
        const std::chrono::duration<double> duration = std::chrono::steady_clock::now() - begin;
        INFO((result ? "" : result.error().message));
        REQUIRE(result);
        return duration.count();
    };
    const std::string plain = list("", "");
    const std::string once = std::format("select {} from t", plain);
    // Each of these takes far longer if every expression is compared with every other one. Both times are
    // taken one after the other, and one such pair is enough: a busy machine slows both, and cannot make the
    // slow one fast.
    const auto is_near = [&](const std::string& query) {
        for (int round = 0; round < 20; ++round) {
            if (time(query) < 10 * time(once))
                return true;
        }
        return false;
    };
    CHECK(is_near(std::format("select {0} from t group by {0}", plain)));
    CHECK(is_near(std::format("select {} from t", list("sum(", ")"))));
    CHECK(is_near(std::format("select a from t order by {}", plain)));
}

TEST_CASE("the deepest expressions run", "[api]") {
    const Database database;
    Connection connection(database);
    REQUIRE(connection.query("create table t as select 1 a"));
    const auto sum = connection.query("select a" + repeat(" + a", 498) + " from t");
    REQUIRE(sum);
    CHECK(connection.query("select " + repeat("-(", 45) + "a" + repeat(")", 45) + " from t"));
    CHECK(connection.query("select a" + repeat(" is null", 490) + " from t"));
    CHECK(connection.query("select a" + repeat(" || a", 490) + " from t"));
    CHECK(connection.query("select a from t where a = 1" + repeat(" or a = 1", 490)));
    CHECK(connection.query("select a from t where a = 1" + repeat(" and a = 1", 490))->rows() == 1);
    const std::string deep = "select a" + repeat(" + a", 400) + " as x from t order by ";
    CHECK(connection.query(deep + "-x"));
    CHECK(connection.query(deep + "x" + repeat(" + x", 400)).error().code == ErrorCode::limit);
    CHECK(connection.query("select 1" + repeat(", 1", 4'096)).error().code == ErrorCode::limit);
}

TEST_CASE("the deepest plans run", "[api]") {
    const Database database;
    Connection connection(database);
    REQUIRE(connection.query("create table t as select 1 a"));

    // Every query adds as many steps as possible.
    const auto nested = [](std::size_t count, const std::string& before, const std::string& after) {
        return repeat(before, count) + "t" + repeat(after, count);
    };
    const std::string before = "(select distinct a + 1 as a from ";
    const std::string after =
        " as x where -a < 9 and exists (select 1) group by a having a / 1 > 0 order by a limit 5)";
    std::size_t deepest = 0;
    while (connection.query("select * from " + nested(deepest + 1, before, after) + " as x"))
        ++deepest;
    CHECK(deepest >= 40);
    CHECK(connection.query("explain analyze select * from " + nested(deepest, before, after) + " as x"));
    CHECK(connection.query("select * from " + nested(deepest + 1, before, after) + " as x").error().code ==
          ErrorCode::limit);

    const std::string exists = "select a from t where exists (";
    CHECK(connection.query(repeat(exists, 40) + "select 1" + repeat(")", 40)));
    CHECK(connection.query(repeat(exists, 60) + "select 1" + repeat(")", 60)).error().code ==
          ErrorCode::limit);
    CHECK(connection.query("select " + repeat("(select a + ", 40) + "1" + repeat(" from t)", 40)));

    // Joins one after another, and subqueries that become joins.
    std::string joins = "with w as (select a from t) select count(*) from w as x0";
    for (int index = 1; index < 60; ++index)
        joins += std::format(" full join w as x{0} on x{0}.a = x0.a", index);
    CHECK(connection.query(joins));
    CHECK(connection.query("select a from t where a = 1" + repeat(" and a in (select a from t)", 60)));
    CHECK(connection.query("select a from t where a = 1" + repeat(" or a in (select a from t)", 60)));
    // Each of them is a join of two tables and a query around it.
    const std::string many =
        "with w as (select x.a from t as x join t as y on x.a = y.a) select a from t where a = 1";
    CHECK(connection.query(many + repeat(" and a in (select a from w)", 60)));
    const std::string more =
        "with w as (select 1 as a from t, t as x, t as y, t as z) select a from t where a = 1";
    CHECK(connection.query(more + repeat(" and a in (select a from w)", 55)).error().code ==
          ErrorCode::limit);

    // Expressions that are put into each other when a subquery becomes a join.
    std::string growing = "select a from t as o where exists (select 1 from ";
    const std::string sum = "o.a" + repeat(" + o.a", 100);
    growing += repeat("(select b + " + sum + " as b from ", 10) + "(select a as b from t where a = o.a)";
    for (int index = 0; index < 10; ++index)
        growing += " as x)";
    CHECK(connection.query(growing + " as x where b > 0)").error().code == ErrorCode::limit);

    // Conditions above an aggregate that become a part of the value.
    const auto conditions = [](const std::string& condition, std::size_t count) {
        return condition + repeat(" and " + condition, count - 1);
    };
    const auto having = [&](std::size_t queries, std::size_t count) {
        std::string query =
            "select count(*) as c from t as u where u.a = t.a having " + conditions("count(*) >= 0", count);
        for (std::size_t index = 0; index < queries; ++index)
            query = std::format("select c from ({}) as q where {}", query, conditions("c >= 0", count));
        return std::format("select ({}) from t", query);
    };
    CHECK(connection.query(having(1, 490)));
    CHECK(connection.query(having(2, 490)));
    CHECK(connection.query(having(20, 100)));
    CHECK(connection.query(having(40, 20)));

    // The value of a subquery is as deep as its parts, and so is what is around it.
    const auto around = [&](std::size_t inside, std::size_t outside) {
        return connection.query("select (select count(*)" + repeat(" + 0", inside) +
                                " from t as u where u.a = t.a)" + repeat(" + 0", outside) + " from t");
    };
    CHECK(around(100, 300));
    CHECK(around(400, 400).error().code == ErrorCode::limit);

    // A column of the subquery that uses the outer row is put into the condition.
    CHECK(connection.query("select a from t where exists (select 1 from (select t.a" + repeat(" + 0", 240) +
                           " as x from t as u) as q where x" + repeat(" + 0", 480) + " = 1)"));

    // Every second level gets a cast that is not in the query.
    CHECK(connection.query("select " + repeat("length(", 90) + "a" + repeat(" || 'x')", 90) + " from t"));
}

TEST_CASE("a connection has options of its own", "[api]") {
    const Database database;
    Connection one(database);
    Connection other(database);
    one.options().max_result_rows = 1;
    one.options().rules.fold_constants = false;
    one.options().document = true;
    REQUIRE(one.query("create table t as select 1 a union all select 2"));
    CHECK_FALSE(one.query("select a from t"));
    const auto rows = other.query("select a from t");
    REQUIRE(rows);
    CHECK(rows->rows() == 2);
    CHECK_FALSE(rows->document());

    const auto result = one.query("select a from t where a > 2 - 1");
    REQUIRE(result);
    CHECK(result->rows() == 1);
    REQUIRE(result->document());
    CHECK(result->document()->contains(R"("disabledRules":["fold-constants"])"));
    CHECK(result->document()->contains(R"("actual":{"rows":1)"));
    CHECK_FALSE(result->document()->contains(R"("measured":null)"));
}

TEST_CASE("a plan is made without running the query", "[api]") {
    const Database database;
    Connection connection(database);
    REQUIRE(connection.query("create table t as select 0 a"));
    for (const std::string_view text : {"select 1 / a from t", "explain analyze select 1 / a from t"}) {
        const auto plan = connection.plan(text);
        REQUIRE(plan);
        CHECK(plan->contains(R"("measured":null)"));
        CHECK(plan->contains(R"("kind":"operator","text":"/")"));
    }
    CHECK_FALSE(connection.plan("drop table t"));
    CHECK(database.catalogue().find("t") != nullptr);
}

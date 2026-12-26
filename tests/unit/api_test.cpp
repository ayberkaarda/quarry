#include "engine/api/database.hpp"
#include "engine/common/text.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <format>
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
    const double once = time(std::format("select {} from t", plain));
    // Each of these takes far longer if every expression is compared with every other one.
    CHECK(time(std::format("select {0} from t group by {0}", plain)) < 10 * once);
    CHECK(time(std::format("select {} from t", list("sum(", ")"))) < 10 * once);
    CHECK(time(std::format("select a from t order by {}", plain)) < 10 * once);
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

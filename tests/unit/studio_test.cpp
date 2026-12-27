// What the studio gets, without a browser. studio/src/engine has tests of the same with the compiled engine.
#include "engine/api/studio.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>

using namespace quarry;

namespace {

std::string value(const Result<std::string>& answer) {
    INFO((answer ? "" : answer.error().message));
    REQUIRE(answer);
    return *answer;
}

std::string error(const Result<std::string>& answer, std::string_view query = {}) {
    REQUIRE_FALSE(answer);
    return error_json(answer.error(), query);
}

/// A file with these bytes that has been looked at.
std::uint32_t add(Studio& studio, std::string name, std::string_view text) {
    const auto id = studio.add_csv(std::move(name), text.size());
    REQUIRE(id);
    std::ranges::copy(text, studio.csv_bytes(*id));
    return *id;
}

} // namespace

TEST_CASE("the studio says where a table came from", "[studio]") {
    Studio studio;
    CHECK(value(studio.tables()) == "[]");
    const std::string sample = value(studio.open_sample());
    CHECK(
        sample.contains(R"({"name":"stations","rows":40,"columns":[{"name":"station_id","type":"INTEGER"})"));
    CHECK(sample.contains(R"("origin":"sample")"));
    CHECK_FALSE(sample.contains(R"("origin":"query")"));

    CHECK(
        value(studio.run("drop table plays; drop table stations; create table stations as select 1 x", {}))
            .contains(
                R"({"name":"stations","rows":1,"columns":[{"name":"x","type":"INTEGER"}],"origin":"query"})"));
    // The sample takes the place of what has its names.
    CHECK(value(studio.open_sample()) == sample);
    CHECK(value(studio.drop_table("PLAYS")) == "null");
    CHECK(error(studio.drop_table("plays")).contains("there is no table plays"));
}

TEST_CASE("the studio runs a query once for its rows and its plan", "[studio]") {
    Studio studio;
    const std::string made =
        value(studio.run("create table t as select 1 a, 'x' b union all select 2, null; select 1 / 0.5;"
                         "select * from t order by a",
                         {}));
    CHECK(made.starts_with(R"({"messages":["table t created with 2 rows"],"plan":{"version":)"));
    CHECK(made.contains(R"("actual":{"rows":2)"));
    CHECK(made.ends_with(
        R"("result":{"id":1,"columns":[{"name":"a","type":"INTEGER"},{"name":"b","type":"VARCHAR"}],"rowCount":2}})"));
    CHECK(value(studio.rows(1, 0, 10)) == R"([["1","x"],["2",null]])");
    CHECK(value(studio.rows(1, 1, 1)) == R"([["2",null]])");
    CHECK(value(studio.rows(1, 7, 1)) == "[]");

    CHECK(value(studio.run("select 3 x", {.with_rows = false, .keep_others = true}))
              .ends_with(R"("result":null})"));
    CHECK(studio.rows(1, 0, 1));
    studio.free_result(1);
    CHECK(error(studio.rows(1, 0, 1)).contains("not there any more"));
    CHECK(value(studio.run(" ", {})).starts_with(R"({"messages":[],"plan":null,"tables":null,)"));
}

TEST_CASE("the studio plans without rules and in another order", "[studio]") {
    Studio studio;
    value(studio.open_sample());
    const std::string text = "select count(*) from plays p join stations s on p.station_id = s.station_id";
    CHECK(value(studio.prepare(text, {.disabled_rules = {"join-order"}}))
              .contains(R"("disabledRules":["join-order"])"));
    CHECK(value(studio.prepare(text, {.join_orders = {"(p \u22c8 s)"}})).contains(R"("measured":null)"));
    CHECK(error(studio.prepare(text, {.disabled_rules = {"speed"}})).contains("there is no rule speed"));
}

TEST_CASE("errors of the studio say how to go on", "[studio]") {
    Studio studio;
    value(studio.run("create table t as select 1 \"Total Amount\", 2 b", {}));
    const std::string query = "select 1,\n  total_amount from t";
    CHECK(
        error(studio.run(query, {}), query) ==
        R"({"code":"binding","message":"there is no column total_amount","hint":"did you mean Total Amount?",)"
        R"("where":{"begin":12,"end":24,"line":2},"replacement":"\"Total Amount\"","memory":null})");
    CHECK(error(studio.run("select 1 / 0 from t", {})).starts_with(R"({"code":"division by zero",)"));

    const std::string need = error(studio.run("select count(*) from t group by b", {.memory_limit = 100}));
    CHECK(need.starts_with(R"({"code":"memory",)"));
    CHECK(need.contains(R"("memory":{"step":"GROUP BY","neededBytes":)"));
    CHECK(need.ends_with(R"("limitBytes":100}})"));
}

TEST_CASE("the studio reads a CSV file in three steps", "[studio]") {
    Studio studio;
    value(studio.run("create table my_file as select 1 x", {}));
    const std::string text = "id;name\n1;\"a\nb\"\n\nx;c\n3;\n4;d;e\n";
    const std::uint32_t id = add(studio, "folder/My file.final.csv", text);
    CHECK(value(studio.inspect_csv(id, {.delimiter = ','})).contains(R"("delimiter":",")"));
    const std::string draft = value(studio.inspect_csv(id, {}));
    CHECK(
        draft.contains(R"("fileName":"folder/My file.final.csv","bytes":30,"delimiter":";","header":true)"));
    CHECK(draft.contains(R"("tableName":"my_file_final")"));
    CHECK(draft.contains(R"("preview":[["1","a\nb"],["x","c"],["3",null],["4","d","e"]])"));
    CHECK(error(studio.keep_csv(id, "new")).contains("not checked"));

    CHECK(error(studio.check_csv(id, {"id"}, {"INTEGER"})).contains("the file has 2 columns, not 1"));
    CHECK(error(studio.check_csv(id, {"a", "A"}, {"INTEGER", "VARCHAR"})).contains("two columns A"));
    CHECK(error(studio.check_csv(id, {"a", "b"}, {"INTEGER", "THING"})).contains("thing"));
    std::size_t most = 0;
    const std::string check =
        value(studio.check_csv(id, {"id", "name"}, {"INTEGER", "VARCHAR"},
                               [&](std::size_t bytes) { most = std::max(most, bytes); }));
    CHECK(most > 0);
    CHECK(check.starts_with(
        R"({"goodRows":2,"badRows":2,"bad":[{"line":5,"column":"id","expected":"INTEGER",)"));
    CHECK(check.contains(R"("record":"x;c"})"));
    CHECK(check.contains(R"({"line":7,"column":null,"expected":"2 fields")"));
    CHECK(check.contains(R"("record":"4;d;e"})"));
    CHECK(check.ends_with(R"("blankLines":1})"));

    CHECK(error(studio.keep_csv(id, "MY_file")).contains("already"));
    CHECK(value(studio.keep_csv(id, "new")).contains(R"("origin":"csv")"));
    CHECK(error(studio.keep_csv(id, "again")).contains("not open any more"));
    CHECK(value(studio.storage("new")).contains(R"({"column":"id","type":"INTEGER","encoding":")"));
}

TEST_CASE("names of files become names of tables", "[studio]") {
    Studio studio;
    const auto name = [&](std::string file) {
        const std::string draft = value(studio.inspect_csv(add(studio, std::move(file), "a,b\n1,2\n"), {}));
        const std::size_t begin = draft.find(R"("tableName":")") + 13;
        return draft.substr(begin, draft.find('"', begin) - begin);
    };
    CHECK(name("Orders 2026-01.csv") == "orders_2026_01");
    CHECK(name("order.csv") == "table_order");
    CHECK(name("2026.csv") == "table_2026");
    CHECK(name("\u00fcber \u00f6l.csv") == "ber_l");
    CHECK(name(".csv") == "csv");
    CHECK(name("---") == "table_1");
}

TEST_CASE("a token that asks somebody else stops a request of the studio", "[studio]") {
    static int questions = 0;
    questions = 0;
    const CancelToken token;
    token.ask([] { return ++questions > 100; });
    Studio studio({.threads = 1}, token);
    value(studio.run("create table t as select 1 a", {}));
    token.reset();
    questions = 0;
    CHECK(error(studio.open_sample()).contains(R"("code":"cancelled")"));
    CHECK(questions == 101);
    token.reset();
    questions = 0;
    CHECK(value(studio.tables()).contains(R"("name":"t")"));
}

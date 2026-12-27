// What the studio gets, without a browser. studio/src/engine has tests of the same with the compiled engine.
#include "engine/api/studio.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdint>
#include <format>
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

/// The value after a key, from a place on. Moves the place behind it.
std::string_view next_value(std::string_view text, std::string_view key, std::size_t& place) {
    const std::string name = std::format("\"{}\":", key);
    const std::size_t begin = text.find(name, place);
    REQUIRE(begin != std::string_view::npos);
    const std::size_t value = begin + name.size();
    place = text.find_first_of(",}", value);
    return text.substr(value, place - value);
}

/// Each step of a query that has run, its side of a join, how far it came and how many rows were taken away
/// before it, as in "project left stopped 5".
std::string endings(Studio& studio, std::string_view query) {
    const std::string answer = value(studio.run(query, {}));
    const std::size_t begin = answer.find("\"steps\":[");
    const std::string_view steps =
        std::string_view(answer).substr(begin, answer.find("\"decisions\":") - begin);
    std::string result;
    for (std::size_t place = 0; steps.find("\"operation\":", place) != std::string_view::npos;) {
        for (const std::string_view key : {"operation", "side", "ending", "leftOut"}) {
            const std::string_view found = next_value(steps, key, place);
            if (key == "leftOut")
                result += found == "0" ? "" : std::format(" {}", found);
            else if (found != "null")
                result += (key == "operation" ? "" : " ") + std::string(found.substr(1, found.size() - 2));
        }
        result += ", ";
    }
    return result;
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
    CHECK(made.starts_with(
        R"({"statements":3,"messages":["table t created with 2 rows"],"explained":false,"plan":{"version":)"));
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
    CHECK(value(studio.run(" ", {}))
              .starts_with(R"({"statements":0,"messages":[],"explained":false,"plan":null,"tables":null,)"));
}

TEST_CASE("the studio says what a script has done before it failed", "[studio]") {
    Studio studio;
    value(studio.run("create table old as select 1 a", {}));
    const auto state = [&] { return value(studio.done()); };
    error(studio.run("create table kept as select 1 a; drop table old; select 1; select 1 / 0", {}));
    CHECK(state() ==
          R"({"statements":3,"messages":["table kept created with 1 rows","table old dropped"],"tables":)"
          R"([{"name":"kept","rows":1,"columns":[{"name":"a","type":"INTEGER"}],"origin":"query"}]})");
    CHECK(state().starts_with(R"({"statements":0,"messages":[],)"));
    value(studio.run("select 1", {}));
    CHECK(state().starts_with(R"({"statements":0,"messages":[],)"));
    error(studio.run("select no from kept", {}));
    CHECK(state().starts_with(R"({"statements":0,"messages":[],"tables":[{"name":"kept")"));
    error(studio.run("select ; drop table kept", {})); // Nothing of a text that is no SQL runs.
    CHECK(state().contains("kept"));
}

TEST_CASE("the studio gives the plan of a query that is explained", "[studio]") {
    Studio studio;
    const auto run = [&](std::string_view how) {
        return value(studio.run(std::format("explain {} select 1 x limit 7", how), {}));
    };
    for (const std::string_view how : {"", "(orders)", "(format json)"}) {
        const std::string answer = run(how);
        CHECK(answer.contains(R"("explained":true,"plan":{"version":)"));
        CHECK(answer.contains(R"("measured":null)"));
    }
    CHECK(run("analyze").contains(R"("measured":{"milliseconds")"));
}

TEST_CASE("the plan says which steps a LIMIT has ended", "[studio]") {
    Studio studio;
    value(studio.open_sample());
    const auto check = [&](std::string_view query, std::string_view expected) {
        INFO(query);
        CHECK(endings(studio, query) == expected);
    };
    // The right side is read completely, also if it is the one with more steps.
    check(
        "select * from plays p join stations s on s.station_id = p.station_id limit 10",
        "limit complete, project stopped 2038, inner join stopped, scan left stopped, scan right complete, ");
    check("select p.seconds from plays p join (select t.track_id from tracks t join credits k on "
          "k.track_id = t.track_id where k.instrument = 'flute') x on x.track_id = p.track_id limit 10",
          "limit complete, project stopped 59, inner join stopped, scan left stopped, inner join right "
          "complete, "
          "scan left complete, project right complete, filter complete, scan complete, ");
    // All rows of a small table are in the first chunk.
    check("select * from stations limit 10", "limit complete, project complete 30, scan complete, ");
    check("select * from stations limit 50", "limit complete, project complete, scan complete, ");
    check("select * from stations offset 5", "limit complete, project complete 5, scan complete, ");
    check("select * from plays offset 5", "limit complete, project complete 5, scan complete, ");
    // A sort and an aggregate read everything before their first row.
    check("select track_id, count(*) from plays group by track_id limit 3",
          "limit complete, project stopped 433, aggregate stopped, scan complete, ");
    check("select * from (select * from plays limit 5) x order by listeners",
          "sort complete, project complete, limit complete, project stopped 2043, scan stopped, ");
    check("select * from stations limit 40", "limit complete, project complete, scan complete, ");
    check("select * from stations offset 100", "limit complete, project complete 40, scan complete, ");
    check("select name from stations union all select region from stations offset 50",
          "limit complete, union all complete 50, project complete 40, scan complete, project complete 10, "
          "scan complete, ");
    check("select name from stations union all select title from tracks limit 50",
          "limit complete, union all stopped 2038, project complete, scan complete, project stopped 2038, "
          "scan stopped, ");
    check("select track_id from plays limit 0", "limit complete, project not run, scan not run, ");
    check("select track_id from plays union all select track_id from credits limit 5",
          "limit complete, union all stopped 2043, project stopped 2043, scan stopped, project not run, scan "
          "not run, ");
    // All 40 rows are read at once, so all are known that the condition finds.
    check("select * from stations where region = 'Coast' limit 3",
          "limit complete, project complete 5, filter complete, scan complete, ");
    check("select count(*) from plays where seconds < 0",
          "project complete, aggregate complete, filter complete, scan complete, ");
}

TEST_CASE("an estimate is compared with the rows before a LIMIT", "[studio]") {
    Studio studio;
    value(studio.open_sample());
    // The projection got no row, and 40 would have come.
    const std::string answer = value(studio.run("select * from stations offset 100", {}));
    std::size_t place = answer.find(R"("operation":"project")");
    REQUIRE(place != std::string::npos);
    CHECK(next_value(answer, "leftOut", place) == "40");
    CHECK(next_value(answer, "qError", place) == "1");
}

TEST_CASE("the plan says what a scan and a limit are about", "[studio]") {
    Studio studio;
    value(studio.run("create table \"a: b\" as select 1 x; create table t as select 1 x", {}));
    const std::string scan = value(studio.prepare("select * from \"a: b\" c offset 5", {}));
    CHECK(scan.contains(R"("limit":{"rows":null,"offset":5})"));
    CHECK(scan.contains(R"("table":{"name":"a: b","alias":"c"},"limit":null)"));
    CHECK(value(studio.prepare("select * from t order by x limit 3", {}))
              .contains(R"("limit":{"rows":3,"offset":0})"));

    // The same short name in two parts of a query.
    const std::string joins = value(studio.prepare(
        "select 1 from t a join \"a: b\" b on a.x = b.x where a.x > (select max(a.x) from \"a: b\" a "
        "join t c on a.x = c.x)",
        {}));
    CHECK(joins.contains(R"({"name":"a","table":"t","step":"scan t AS a)"));
    CHECK(joins.contains(R"({"name":"a","table":"a: b","step":"scan a: b AS a)"));
    CHECK(joins.contains(R"("exhaustive":true)"));

    std::string many = "select count(*) from t as x0";
    for (int index = 1; index < 14; ++index)
        many += std::format(" join t as x{0} on x{0}.x = x0.x", index);
    CHECK(value(studio.prepare(many, {})).contains(R"("exhaustive":false,"considered":2,)"));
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

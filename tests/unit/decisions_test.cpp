// What the decision log says: that its numbers belong to the plan, that every change has a
// text, and which orders of the joins are not allowed.
#include "engine/api/database.hpp"
#include "engine/bind/binder.hpp"
#include "engine/exec/evaluate.hpp"
#include "engine/opt/join_order.hpp"
#include "engine/opt/optimiser.hpp"
#include "engine/sql/parser.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <format>
#include <string>
#include <vector>

using namespace quarry;

namespace {

Result<Vector> evaluate(const bind::Expression& expression, const DataChunk& chunk) {
    return exec::evaluate(expression, chunk, chunk.selection);
}

bind::PlanPtr bound(const std::string& text, const Database& database) {
    const auto statement = sql::parse_one(text);
    REQUIRE(statement);
    auto plan = bind::bind_query(*std::get<sql::QueryPtr>(statement->node), text, database.catalogue());
    INFO(text << "\n" << (plan ? "" : plan.error().message));
    REQUIRE(plan);
    return std::move(*plan);
}

opt::Optimised explained(const std::string& text, const Database& database) {
    auto result = opt::optimise(bound(text, database), {.explain = true}, evaluate);
    REQUIRE(result);
    return std::move(*result);
}

/// The only joins of a query.
opt::JoinReport joins_of(const std::string& text, const Database& database) {
    opt::Optimised result = explained(text, database);
    INFO(text);
    REQUIRE(result.decisions.joins.size() == 1);
    return std::move(result.decisions.joins[0]);
}

void run(Connection& connection, const std::string& text) {
    const auto done = connection.query(text);
    INFO(text << "\n" << (done ? "" : done.error().message));
    REQUIRE(done);
}

/// small has 10 rows, middle 100 and large 1,000. `k` is different in each row, `g` has 5 values,
/// `z` is null in most rows, and `s` is a text.
void fill(Connection& connection) {
    run(connection, "create table small as select 0 as k, 0 as g union all select 1, 1 union all select 2, 2 "
                    "union all select 3, 3 union all select 4, 4 union all select 5, 0 union all select 6, 1 "
                    "union all select 7, 2 union all select 8, 3 union all select 9, 4");
    const std::string columns = "k, k % 5 as g, case when k % 10 = 0 then k end as z, "
                                "cast(k % 50 as varchar) || 'x' as s";
    run(connection,
        std::format("create table middle as select {} from (select a.k + 10 * b.k as k from small "
                    "as a, small as b) as n",
                    columns));
    run(connection, std::format("create table large as select {} from (select a.k + 10 * b.k + 100 * c.k as "
                                "k from small as a, small as b, small as c) as n",
                                columns));
}

bool is_join(const bind::PlanLine& line) { return line.operation.contains("join"); }

} // namespace

TEST_CASE("the costs in the log are those of the plan", "[decisions]") {
    const Database database;
    Connection connection(database);
    fill(connection);
    for (const char* const query : {
             "select a.k, c.g from small as a, middle as b, large as c where a.k = b.g and b.k = c.k",
             // A condition above an outer join, inside of another group of joins.
             "select q.k, d.k from (select a.k, b.z as z from large as a left join middle as b on a.k = b.k "
             "full join small as n on a.k = n.k) as q join large as c on q.z = c.z join middle as d on c.g = "
             "d.k",
             "select a.k from large as a left join middle as b on a.k = b.k join small as c on b.g = c.g",
             "select count(*) from (select a.k, b.z from large as a left join middle as b on a.k = b.k left "
             "join small as c on b.z = c.k) as q full join middle as d on q.z = d.k",
             "select a.k from large as a, small as b where a.g = b.g and a.k > (select avg(c.k) from middle "
             "as c where c.g = b.g)",
             "select a.k from middle as a where exists (select 1 from large as b left join small as c on b.k "
             "= c.k where c.g is null and b.g = a.g)",
         }) {
        INFO(query);
        const opt::Optimised result = explained(query, database);
        double log = 0;
        for (const opt::JoinReport& joins : result.decisions.joins)
            log += joins.orders.front().nanoseconds;
        double plan = 0;
        for (std::size_t index = 0; index < result.lines.size(); ++index)
            plan += is_join(result.lines[index]) ? result.estimates[index].nanoseconds : 0;
        CHECK(log == Catch::Approx(plan).epsilon(1e-9));
    }
}

TEST_CASE("the largest result between two joins", "[decisions]") {
    const Database database;
    Connection connection(database);
    fill(connection);
    const opt::Optimised result = explained(
        "select a.k, c.k from small as a, middle as b, large as c where a.k = b.g and b.k = c.k", database);
    double most = 0;
    bool top = true;
    for (std::size_t index = 0; index < result.lines.size(); ++index) {
        if (!is_join(result.lines[index]))
            continue;
        if (!std::exchange(top, false))
            most = std::max(most, result.estimates[index].rows);
    }
    const std::vector<opt::OrderReport>& orders = result.decisions.joins.at(0).orders;
    CHECK(most > 10);
    CHECK(orders.at(0).most_rows == Catch::Approx(most));
    // All pairs of small and large are 10,000 rows, but this order is never listed, and the others have
    // 100 rows in the middle.
    for (const opt::OrderReport& order : orders)
        CHECK(order.most_rows == Catch::Approx(100).epsilon(0.1));
}

TEST_CASE("why other orders are worse", "[decisions]") {
    const Database database;
    Connection connection(database);
    fill(connection);
    const opt::JoinReport two = joins_of("select 1 from small as a, large as b where a.k = b.k", database);
    REQUIRE(two.orders.size() == 2);
    CHECK(two.orders[0].order == "(b ⋈ a)");
    CHECK(two.orders[0].reason == "There is no other order.");
    CHECK(two.orders[1].written);
    CHECK(two.orders[1].reason == "In (a ⋈ b) the hash table would have 1,000 rows and not 10.");

    const opt::JoinReport three =
        joins_of("select 1 from large as a, large as b, small as c where a.k = b.k and b.k = c.k", database);
    REQUIRE(three.orders.size() > 2);
    for (std::size_t index = 1; index < three.orders.size(); ++index) {
        const opt::OrderReport& order = three.orders[index];
        INFO(order.order << ": " << order.reason);
        CHECK_FALSE(order.reason.contains("the same order"));
        CHECK((order.reason.contains(" takes ") || order.reason.contains("the hash table would have")));
        // It begins with a join that this order really has.
        const std::size_t begin = order.reason.find('(');
        const std::size_t end = std::min(order.reason.find(" takes "), order.reason.find(" the hash table"));
        CHECK(order.order.contains(order.reason.substr(begin, end - begin)));
    }
    CHECK(std::ranges::any_of(three.orders, [](const opt::OrderReport& order) {
        return order.reason.contains(" takes ") && order.reason.contains(" gives 1,0");
    }));
}

TEST_CASE("a value of a subquery waits for all tables of the query", "[decisions]") {
    const Database database;
    Connection connection(database);
    fill(connection);
    // 7 has two rows in twice, which is an error, but no row of the query has a 7.
    run(connection, "create table twice as select k, g from middle union all select 7, 7");
    run(connection, "create table two as select 1 as k union all select 2");
    const std::string query = "select a.k, (select t.g from twice as t where t.k = a.k) as v from large as "
                              "a, two as b where a.k = b.k";
    const opt::JoinReport joins = joins_of(query, database);
    REQUIRE(joins.relations.size() == 3);
    CHECK(joins.relations[2].needs == std::vector<std::string>{"a", "b"});
    CHECK(connection.query(query));
    connection.set_join_orders({"((a t) b)"});
    const auto early = connection.query(query);
    REQUIRE_FALSE(early);
    CHECK(early.error().message.contains("is not possible"));
    connection.set_join_orders({"((b a) t)"});
    CHECK(connection.query(query));
}

TEST_CASE("a LIMIT keeps the order if something can fail", "[decisions]") {
    const Database database;
    Connection connection(database);
    fill(connection);
    run(connection, "create table wide as select k, cast(k as decimal(38,0)) as d from large");
    const std::string joined = "from small as a, large as b, middle as c where a.k = b.k and b.g = c.k";
    const std::string sums = "from small as a, wide as b where a.k = b.k limit 5) as q";
    struct Case {
        std::string query;
        bool stays;
    };
    for (const Case& example : {
             Case{std::format("select 12 / b.k {} limit 1", joined), true},
             Case{std::format("select b.k {} limit 1", joined), false},
             Case{std::format("select 12 / b.k {}", joined), false},
             Case{std::format("select 12 / b.k {} order by 1 limit 1", joined), false},
             // The condition is below the joins and the LIMIT.
             Case{std::format("select b.k {} and 12 / a.g > 1 limit 1", joined), true},
             Case{"select b.k from (select 12 / k as k from small) as a, large as b where a.k = b.k limit 1",
                  true},
             // Which group comes first depends on the order too.
             Case{std::format("select 12 / n from (select count(*) as n {} group by b.k) as q limit 1",
                              joined),
                  true},
             Case{std::format("select n from (select count(*) as n {} group by b.k) as q limit 1", joined),
                  false},
             Case{std::format("select 12 / n from (select b.k as n {} order by 1) as q limit 1", joined),
                  true},
             // Which rows a sum gets.
             Case{std::format("select sum(d) from (select b.d {}", sums), true},
             Case{std::format("select avg(d) from (select b.d {}", sums), false},
             Case{std::format("select sum(k) from (select b.k {}", sums), false},
         }) {
        const opt::JoinReport joins = joins_of(example.query, database);
        INFO(example.query);
        CHECK((joins.algorithm == "as written") == example.stays);
        CHECK(joins.orders.at(0).written == example.stays);
        CHECK(joins.note.contains("LIMIT") == example.stays);
    }
    // Something above the joins fails, but the LIMIT is only below them.
    const opt::Optimised above =
        explained("select 1 from (select b.k from small as a, large as b where a.k = "
                  "b.k limit 2) as q join middle as c on 12 / q.k = c.k",
                  database);
    REQUIRE(above.decisions.joins.size() == 2);
    CHECK(above.decisions.joins[0].algorithm == "as written");
    CHECK(above.decisions.joins[1].algorithm == "dynamic programming");
}

TEST_CASE("joins that keep their order are listed once", "[decisions]") {
    const Database database;
    Connection connection(database);
    fill(connection);
    std::string query = "select 12 / t0.k from small as t0";
    for (int table = 1; table < 30; ++table)
        query += std::format(" join small as t{0} on t{0}.k = t{1}.k", table, table - 1);
    const opt::JoinReport joins = joins_of(query + " limit 1", database);
    CHECK(joins.relations.size() == 30);
    CHECK(joins.orders.size() == 1);
    // Joins in a relation of the others are a group of their own.
    const opt::Optimised nested = explained(
        "select 12 / a.k from small as a join (select b.k, count(*) as n from middle as b join large as c on "
        "b.k = c.k group by b.k) as q on a.k = q.k join small as d on d.k = a.k limit 1",
        database);
    REQUIRE(nested.decisions.joins.size() == 2);
    CHECK(nested.decisions.joins[0].relations.size() == 2);
    CHECK(nested.decisions.joins[1].relations.size() == 3);
}

TEST_CASE("a greedy order is only taken if it is cheaper", "[decisions]") {
    const Database database;
    Connection connection(database);
    fill(connection);
    // Only one row of odd has a z, so greedy joins the two large tables first, because that gives one row.
    // It is cheaper to join small to each of them.
    run(connection, "create table odd as select k, case when k = 1 then 1 end as z from large");
    const std::string tail =
        ", small as x3, small as x4, small as x5, small as x6, small as x7, small as x8, "
        "small as x9, small as x10, small as x11, small as x12, small as x13 where x2.z = "
        "q.z and x2.k = x3.k";
    std::string chain;
    for (int table = 4; table <= 13; ++table)
        chain += std::format(" and x{}.k = x{}.k", table - 1, table);
    const opt::JoinReport stays = joins_of(
        "select 1 from odd as x2, (select x1.z as z from odd as x1, small as x0 where x1.k = x0.k) as q" +
            tail + chain,
        database);
    CHECK(stays.relations.size() == 14);
    CHECK(stays.algorithm == "as written");
    REQUIRE(stays.orders.size() == 1);
    CHECK(stays.orders[0].written);
    // The same tables in a bad order.
    const opt::JoinReport other = joins_of(
        "select 1 from (select x1.z as z from small as x0, odd as x1 where x1.k = x0.k) as q, odd as x2" +
            tail + chain,
        database);
    CHECK(other.algorithm == "greedy search");
    REQUIRE(other.orders.size() == 2);
    CHECK(other.orders[1].written);
    CHECK(other.orders[0].nanoseconds < other.orders[1].nanoseconds);
    CHECK(stays.orders[0].nanoseconds < other.orders[0].nanoseconds);
}

TEST_CASE("the log says where an estimate comes from", "[decisions]") {
    const Database database;
    Connection connection(database);
    fill(connection);
    using opt::Basis;
    struct Case {
        const char* condition;
        Basis basis;
    };
    for (const Case& example : {
             Case{"z is null", Basis::counted},
             Case{"g = 3", Basis::common_values},
             Case{"k < 100", Basis::histogram},
             Case{"s like '1%'", Basis::sample},
             Case{"k % 7 = 3", Basis::sample},
             Case{"k = g", Basis::distinct},
             Case{"k + g > 100", Basis::guess},
             Case{"g = 3 and k + g > 100", Basis::guess},
             Case{"g = 3 and s like '1%'", Basis::sample},
         }) {
        const opt::Optimised result =
            explained(std::format("select 1 from large where {}", example.condition), database);
        INFO(example.condition);
        const auto filter = std::ranges::find(result.lines, "filter", &bind::PlanLine::operation);
        REQUIRE(filter != result.lines.end());
        const opt::StepEstimate& estimate =
            result.estimates[static_cast<std::size_t>(filter - result.lines.begin())];
        CHECK(name_of(estimate.basis) == name_of(example.basis));
        REQUIRE_FALSE(estimate.notes.empty());
        CHECK(name_of(std::ranges::max(estimate.notes, {}, &opt::ShareNote::basis).basis) ==
              name_of(example.basis));
    }
}

TEST_CASE("a rule has changes exactly if the plan is another one", "[decisions]") {
    const Database database;
    Connection connection(database);
    fill(connection);
    int changed = 0;
    for (const char* const query : {
             // Nothing to do.
             "select k from small",
             // Two conditions of one step instead of one, which is the same plan.
             "select k from small where k = 1 and g = 2",
             "select k from small where (k = 1 and g = 2) and k = 1",
             // The same text twice.
             "select a.k from small as a, small as b where a.k = 1 and a.k = 1 and b.k = 2",
             "select a.k from small as a, small as b where (a.k = 1 or a.k = 1) and a.k = b.k and a.k = b.k",
             // Only a projection is new or gone.
             "select *, a.k as p, b.g as q from small as a full join middle as b using (k)",
             "select x.k from (select k, count(*) as n from small group by k) as x",
             "select 1 from large as a where 1 not in (select b.g from middle as b full join small as c on "
             "b.k = "
             "c.k where b.s = 'a')",
             "select a.g, count(*) from middle as a where 0 = a.k and a.s = 'a' and (0 = a.g or a.k < a.g) "
             "group by a.g",
         }) {
        INFO(query);
        const opt::Optimised result = explained(query, database);
        std::vector<bind::PlanLine> before = result.decisions.written;
        for (const opt::RuleReport& report : result.decisions.rules) {
            INFO(report.rule->name);
            CHECK(report.changes.empty() == report.before.empty());
            CHECK(report.changes.empty() == report.after.empty());
            // The plans follow each other without a gap.
            if (!report.before.empty()) {
                CHECK(std::ranges::equal(before, report.before, {}, &bind::PlanLine::text,
                                         &bind::PlanLine::text));
                before = report.after;
                ++changed;
            }
        }
        CHECK(std::ranges::equal(before, result.lines, {}, &bind::PlanLine::text, &bind::PlanLine::text));
    }
    CHECK(changed > 10);
}

TEST_CASE("the time of the optimiser does not contain the log", "[decisions]") {
    const Database database;
    Connection connection(database);
    fill(connection);
    // Ten tables that are all joined with each other have a long list of orders.
    std::string query = "select 1 from small as x0";
    for (int table = 1; table < 10; ++table)
        query += std::format(", small as x{}", table);
    query += " where 1 = 1";
    for (int table = 1; table < 10; ++table) {
        for (int other = 0; other < table; ++other)
            query += std::format(" and x{}.k = x{}.k", other, table);
    }
    auto alone = std::chrono::nanoseconds::max();
    auto logged = std::chrono::nanoseconds::max();
    // With the list it would be more than twice as much. The shortest times count, and other programs may
    // disturb the first ones.
    const auto is_right = [&] { return logged < alone * 3 / 2; };
    for (int round = 0; round < 5 || (round < 50 && !is_right()); ++round) {
        auto plan = bound(query, database);
        const auto begin = std::chrono::steady_clock::now();
        REQUIRE(opt::optimise(std::move(plan), {}, evaluate));
        alone = std::min(alone, std::chrono::nanoseconds(std::chrono::steady_clock::now() - begin));
        logged = std::min(logged, explained(query, database).decisions.time);
    }
    CHECK(is_right());
}

TEST_CASE("each group of joins gets its own order", "[decisions]") {
    const Database database;
    Connection connection(database);
    fill(connection);
    const std::string part = "select a.k from small as a, middle as b where a.k = b.k";
    const auto result = opt::optimise(bound(part + " union all " + part, database),
                                      {.join_orders = {"(a b)", "(b a)"}, .explain = true}, evaluate);
    REQUIRE(result);
    REQUIRE(result->decisions.joins.size() == 2);
    CHECK(result->decisions.joins[0].orders.at(0).order == "(a ⋈ b)");
    CHECK(result->decisions.joins[1].orders.at(0).order == "(b ⋈ a)");
}

TEST_CASE("two keys between the same tables", "[decisions]") {
    const Database database;
    Connection connection(database);
    fill(connection);
    // Without looking at both keys together it would be 20.
    const opt::Optimised result =
        explained("select 1 from middle as a, middle as b where a.k = b.k and a.g = b.g", database);
    CHECK(result.estimates.at(0).rows == Catch::Approx(100).epsilon(0.05));
}

TEST_CASE("an order of the joins needs the rule for it", "[decisions]") {
    const Database database({.rules = opt::Rules::none()});
    Connection connection(database);
    CHECK(connection.query("select 1"));
    connection.set_join_orders({"(a b)"});
    const auto result = connection.query("select 1");
    REQUIRE_FALSE(result);
    CHECK(result.error().message.contains("the rule join-order is off"));
    connection.set_join_orders({});
    CHECK(connection.query("select 1"));
}

TEST_CASE("steps know the parts of the query that they come from") {
    const Database database;
    Connection connection(database);
    fill(connection);
    const std::string text = "select s.g, count(*) from small s join middle m on s.k = m.k "
                             "where m.g > 1 and s.g + m.g < 7 group by s.g order by 2 limit 3 offset 1";
    const opt::Optimised result = explained(text, database);
    const auto places = [&](std::string_view operation) {
        std::string found;
        for (const bind::PlanLine& line : result.decisions.written) {
            if (line.operation != operation)
                continue;
            for (const SourceRange& place : line.places)
                found += "[" + text.substr(place.begin, place.end - place.begin) + "]";
        }
        return found;
    };
    CHECK(places("scan") == "[small s][middle m]");
    CHECK(places("filter") == "[m.g > 1][s.g + m.g < 7]");
    CHECK(places("aggregate") == "[count(*)][s.g]");
    CHECK(places("sort") == "[2]");
    CHECK(places("limit") == "[3 offset 1]");
}

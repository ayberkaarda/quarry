// The search for the order of joins against all orders, that every order gives the same
// rows, the estimates, and what the decision log says.
#include "engine/api/database.hpp"
#include "engine/bind/binder.hpp"
#include "engine/common/text.hpp"
#include "engine/exec/evaluate.hpp"
#include "engine/opt/join_order.hpp"
#include "engine/opt/optimiser.hpp"
#include "engine/opt/rewrite.hpp"
#include "engine/sql/parser.hpp"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <format>
#include <functional>
#include <limits>
#include <random>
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
    auto moved = opt::move_conditions(std::move(*plan));
    REQUIRE(moved);
    return std::move(*moved);
}

const bind::Plan& joins_of(const bind::Plan& plan) {
    const bind::Plan* step = &plan;
    while (!opt::JoinGraph::begins_at(*step)) {
        REQUIRE(step->inputs.size() == 1);
        step = step->inputs[0].get();
    }
    return *step;
}

/// Tables t0 to t7 with the columns a, b and c, and random sizes and values.
void fill(Connection& connection, std::mt19937& random, std::size_t most_rows) {
    const auto number = [&](std::size_t limit) { return static_cast<std::size_t>(random() % limit); };
    REQUIRE(connection.query("create table numbers as select 0 as x union all select 1 union all select 2 "
                             "union all select 3 union all select 4 union all select 5"));
    for (int table = 0; table < 8; ++table) {
        const std::size_t rows = 1 + number(most_rows);
        const std::size_t values = 1 + number(8);
        const auto done =
            connection.query(std::format("create table t{0} as select cast((n * 7 + {1}) % {2} as integer) "
                                         "as a, case when n % 5 = {3} then null "
                                         "else cast(n % {4} as integer) end as b, cast(n as integer) as c "
                                         "from (select p.x + 6 * q.x + 36 * r.x "
                                         "as n from numbers p, numbers q, numbers r) as s where n < {5}",
                                         table, number(5), values, number(7), 1 + number(8), rows));
        INFO((done ? "" : done.error().message));
        REQUIRE(done);
    }
}

/// Every tree over these relations that the graph allows, with both sides for the hash table.
// NOLINTNEXTLINE(misc-no-recursion)
std::vector<opt::JoinTree> all_trees(const opt::JoinGraph& graph, unsigned set, bool only_linked) {
    if ((set & (set - 1)) == 0) {
        std::size_t relation = 0;
        while ((set >> relation & 1U) == 0)
            ++relation;
        return {{.relation = relation, .sides = {}}};
    }
    std::vector<opt::JoinTree> trees;
    for (unsigned left = (set - 1) & set; left != 0; left = (left - 1) & set) {
        const opt::RelationSet a{left};
        const opt::RelationSet b{set ^ left};
        if (!graph.can_join(a, b) || (only_linked && !graph.are_linked(a, b)))
            continue;
        const auto lefts = all_trees(graph, left, only_linked);
        const auto rights = all_trees(graph, set ^ left, only_linked);
        for (const opt::JoinTree& first : lefts) {
            for (const opt::JoinTree& second : rights)
                trees.push_back({.relation = 0, .sides = {first, second}});
        }
    }
    return trees;
}

std::vector<std::string> sorted_rows(QueryResult& result) {
    std::vector<std::string> rows;
    while (const auto chunk = result.next()) {
        for (std::size_t row = 0; row < chunk->size; ++row) {
            std::string line;
            for (const Vector& column : chunk->columns)
                line += to_text(column, row) + "|";
            rows.push_back(line);
        }
    }
    std::ranges::sort(rows);
    return rows;
}

/// A query over `count` tables. `shape` is a chain, a star or a clique.
std::string query_of(std::size_t count, std::string_view shape, std::string_view items = "count(*)") {
    std::string from;
    std::string where;
    for (std::size_t table = 0; table < count; ++table) {
        from += std::format("{}t{} as x{}", table == 0 ? "" : ", ", table % 8, table);
        for (std::size_t other = 0; other < table; ++other) {
            if ((shape == "chain" && other + 1 != table) || (shape == "star" && other != 0))
                continue;
            const char first = "abc"[(table + other) % 3];
            const char second = "abc"[table % 3];
            where +=
                std::format("{}x{}.{} = x{}.{}", where.empty() ? "" : " and ", other, first, table, second);
        }
    }
    return std::format("select {} from {} where {}", items, from, where);
}

const std::vector<std::string>& mixed_queries() {
    static const std::vector<std::string> queries = {
        // Joins that depend on what comes before them.
        "select x0.a, x1.c, x2.c, x3.b from t0 as x0 join t1 as x1 on x0.a = x1.a left join t2 as x2 on x1.b "
        "= x2.a "
        "join t3 as x3 on x0.b = x3.a",
        "select x0.a, x1.c, x2.c from t0 as x0 left join t1 as x1 on x0.a = x1.a left join t2 as x2 on x1.b "
        "= x2.a "
        "where x0.c < 9 or x2.a is null",
        "select x0.a, x1.c from t0 as x0, t1 as x1, t2 as x2 where x0.a = x1.a and x1.b = x2.b and exists "
        "(select 1 "
        "from t3 as x3 where x3.a = x0.b and x3.c > x1.c)",
        "select x0.a, x1.c from t0 as x0, t1 as x1 where x0.a = x1.a and not exists (select 1 from t2 as x2 "
        "where "
        "x2.a = x0.b) and x1.b in (select a from t3) and x0.c not in (select b from t4 where b is not null)",
        "select x0.a, x1.c, x2.a from t0 as x0, t1 as x1, t2 as x2 where x0.a = x1.a and x1.b = x2.a and "
        "x0.c > (select avg(x3.c) from t3 as x3 where x3.a = x2.b)",
        "select x0.a, x1.c, (select max(x2.c) from t2 as x2 where x2.a = x0.b) from t0 as x0, t1 as x1, t3 "
        "as x3 "
        "where x0.a = x1.a and x1.c = x3.c",
        "select x0.a, x1.c from t0 as x0, t1 as x1, t2 as x2 where x0.a = x1.a and x1.b = x2.b and (x0.c = 3 "
        "or "
        "exists (select 1 from t3 as x3 where x3.a = x0.b) or x2.a in (select b from t4))",
        "select x0.c, x1.c, x2.c from t0 as x0 join t1 as x1 on x0.a = x1.a left join t2 as x2 on x0.b = "
        "x2.b and "
        "x1.c < x2.c, t3 as x3 where x3.a = x2.a",
        // All pairs are needed for x0 and x1, because the condition uses both.
        "select x0.c, x1.c, x2.c from t0 as x0, t1 as x1, t2 as x2 where x0.a + 0.5 + x1.a = x2.a + 0.5",
        "select x0.c, x1.c, m from t0 as x0, t1 as x1, (select max(a) as m from t2) as q where x0.a = q.m "
        "and "
        "x1.b = x0.b",
        "select x0.c, x1.c from t0 as x0, t1 as x1, t2 as x2 where x0.a = x1.a and x2.a = 0",
    };
    return queries;
}

} // namespace

TEST_CASE("the search finds the cheapest of all orders", "[optimiser]") {
    std::mt19937 random(7); // NOLINT(*-msc51-cpp): always the same numbers
    for (int round = 0; round < 4; ++round) {
        const Database database;
        Connection connection(database);
        fill(connection, random, 200);
        std::vector<std::string> queries = mixed_queries();
        for (const char* const shape : {"chain", "star"}) {
            for (std::size_t count = 2; count <= 7; ++count)
                queries.push_back(query_of(count, shape));
        }
        for (std::size_t count = 3; count <= 5; ++count)
            queries.push_back(query_of(count, "clique"));
        for (const std::string& query : queries) {
            INFO(query);
            const bind::PlanPtr plan = bound(query, database);
            opt::Estimator estimator(evaluate);
            const opt::JoinGraph graph(joins_of(*plan), estimator);
            const unsigned all = (1U << graph.relations().size()) - 1;
            double best = graph.cost(graph.written());
            // An order without a tree would make the comparison say nothing.
            const auto trees = all_trees(graph, all, true);
            REQUIRE_FALSE(trees.empty());
            for (const opt::JoinTree& tree : trees)
                best = std::min(best, graph.cost(tree));
            const opt::OrderChoice choice = *opt::choose_order(graph, 5);
            CHECK(choice.algorithm == opt::OrderAlgorithm::dynamic_programming);
            CHECK(graph.cost(choice.tree) == Catch::Approx(best).epsilon(1e-6));
            CHECK(choice.nanoseconds == Catch::Approx(best).epsilon(1e-6));
            // The list begins with the best one, gets dearer, and has no order twice.
            REQUIRE_FALSE(choice.best.empty());
            for (std::size_t index = 0; index + 1 < choice.best.size(); ++index) {
                CHECK(graph.cost(choice.best[index]) <= graph.cost(choice.best[index + 1]) * (1 + 1e-9));
                CHECK_FALSE(opt::same_joins(choice.best[index], choice.best[index + 1]));
            }
            // Trees that differ only in their sides are one order.
            std::vector<const opt::JoinTree*> different;
            if (trees.size() < 3'000) {
                for (const opt::JoinTree& tree : trees) {
                    if (std::ranges::none_of(different,
                                             [&](const auto* other) { return same_joins(tree, *other); }))
                        different.push_back(&tree);
                }
                CHECK(choice.considered == static_cast<double>(different.size()));
            }
        }
    }
}

TEST_CASE("every order of the joins gives the same rows", "[optimiser]") {
    std::mt19937 random(11); // NOLINT(*-msc51-cpp): always the same numbers
    std::size_t tried = 0;
    for (int round = 0; round < 6; ++round) {
        const Database database;
        Connection connection(database);
        fill(connection, random, 14);
        std::vector<std::string> queries = mixed_queries();
        queries.push_back(query_of(5, "chain", "x0.c, x2.c, x4.c"));
        queries.push_back(query_of(4, "clique", "x0.c, x2.c, x3.c"));
        for (const std::string& query : queries) {
            const bind::PlanPtr plan = bound(query, database);
            opt::Estimator estimator(evaluate);
            const opt::JoinGraph graph(joins_of(*plan), estimator);
            // Also orders with pairs that nobody needs.
            auto trees = all_trees(graph, (1U << graph.relations().size()) - 1, false);
            std::ranges::shuffle(trees, random);
            trees.resize(std::min<std::size_t>(trees.size(), 40));
            Database without({.rules = opt::Rules::none()});
            for (const storage::TablePtr& table : database.catalogue().tables())
                REQUIRE(without.create(table));
            Connection plain(without);
            auto expected = plain.query(query);
            REQUIRE(expected);
            const std::vector<std::string> rows = sorted_rows(*expected);
            for (const opt::JoinTree& tree : trees) {
                const std::string order = graph.to_text(tree);
                INFO(query << "\n" << order);
                connection.set_join_orders({order});
                auto result = connection.query(query);
                INFO((result ? "" : result.error().message));
                REQUIRE(result);
                CHECK(sorted_rows(*result) == rows);
                ++tried;
            }
            connection.set_join_orders({});
        }
    }
    CHECK(tried > 1'000);
}

TEST_CASE("many tables are put in order quickly", "[optimiser]") {
    const Database database;
    Connection connection(database);
    std::mt19937 random(3); // NOLINT(*-msc51-cpp): always the same numbers
    fill(connection, random, 100);
    for (const char* const shape : {"chain", "star", "clique"}) {
        for (const std::size_t count : {std::size_t{12}, std::size_t{13}, std::size_t{25}}) {
            const std::string query = query_of(count, shape);
            INFO(shape << " of " << count);
            const auto statement = sql::parse_one(query);
            REQUIRE(statement);
            auto plan =
                bind::bind_query(*std::get<sql::QueryPtr>(statement->node), query, database.catalogue());
            REQUIRE(plan);
            const auto begin = std::chrono::steady_clock::now();
            const auto optimised = opt::optimise(std::move(*plan), {}, evaluate);
            const std::chrono::duration<double> time = std::chrono::steady_clock::now() - begin;
            REQUIRE(optimised);
            // A usual build needs a twentieth of it. Sanitizers are slow.
            CHECK(time.count() < 4);
            auto listed = connection.query("explain " + query);
            REQUIRE(listed);
            bool greedy = false;
            while (const auto chunk = listed->next()) {
                for (std::size_t row = 0; row < chunk->size; ++row)
                    greedy = greedy || to_text(chunk->columns[0], row).contains("by greedy search");
            }
            CHECK(greedy == (count > opt::max_searched_relations));
        }
    }
}

TEST_CASE("a greedy order gives the same rows", "[optimiser]") {
    std::mt19937 random(5); // NOLINT(*-msc51-cpp): always the same numbers
    for (int round = 0; round < 3; ++round) {
        std::vector<std::vector<std::string>> results;
        const std::mt19937 same = random;
        for (const bool order : {true, false}) {
            random = same;
            opt::Rules rules;
            rules.join_order = order;
            const Database database({.rules = rules});
            Connection connection(database);
            fill(connection, random, 9);
            std::string query = query_of(13, "star", "x0.c, x5.c, x12.c");
            query += " and exists (select 1 from t1 as y where y.a = x3.a)";
            auto result = connection.query(query);
            REQUIRE(result);
            results.push_back(sorted_rows(*result));
        }
        CHECK(results[0] == results[1]);
    }
}

TEST_CASE("orders of joins as text", "[optimiser]") {
    const Database database;
    Connection connection(database);
    REQUIRE(connection.query("create table a as select 1 as x"));
    REQUIRE(connection.query("create table b as select 1 as x"));
    REQUIRE(connection.query("create table \"odd (name)\" as select 1 as x"));
    const std::string query = "select 1 from a, b, \"odd (name)\" as \"odd (name)\" where a.x = b.x and "
                              "b.x = \"odd (name)\".x";
    for (const char* const good :
         {"((a b) \"odd (name)\")", "(A,(B \"odd (name)\"))", "((b ⋈ a) ⋈ \"odd (name)\")"}) {
        INFO(good);
        connection.set_join_orders({good});
        const auto result = connection.query(query);
        INFO((result ? "" : result.error().message));
        CHECK(result);
    }
    for (const char* const bad : {"", "a", "(a", "(a b", "(a b c)", "((a b) c) d", "()", ")", "(a b)",
                                  "(a \"b)", "((a a) b)", "(a (b c))"}) {
        INFO(bad);
        connection.set_join_orders({bad});
        CHECK_FALSE(connection.query(query));
    }
    connection.set_join_orders({"(b (a \"odd (name)\"))"});
    const auto pairs = connection.query(query);
    CHECK(pairs); // makes all pairs of two tables, but it was asked for
    connection.set_join_orders({"(q a)"});
    CHECK(connection.query("select 1 from b")); // there is nothing to put in order
    const auto dependent =
        connection.query("select 1 from a where exists (select 1 from b as q where q.x = a.x)");
    REQUIRE_FALSE(dependent);
    CHECK(dependent.error().message.contains("is not possible"));
}

TEST_CASE("estimates come from the statistics", "[optimiser]") {
    const Database database;
    Connection connection(database);
    REQUIRE(connection.query(
        "create table d as select 0 as x union all select 1 union all select 2 union all select 3 "
        "union all select 4 union all select 5 union all select 6 union all select 7 union all "
        "select 8 union all select 9"));
    REQUIRE(connection.query(
        "create table t as select n, n % 100 as h, case when n % 4 = 0 then null else n % 10 end as z, "
        "date '2020-01-01' + n % 1000 as day, cast(n % 50 as varchar) || 'x' as s, n * 0.5 as f from (select "
        "a.x + "
        "10 * b.x + 100 * c.x + 1000 * e.x as n from d as a, d as b, d as c, d as e) as q"));
    REQUIRE(connection.query("create table k as select n as id, n % 7 as g from t where n < 500"));
    struct Case {
        const char* query;
        double most; // q-error
    };
    for (const Case& example : {
             Case{"select 1 from t where n < 2500", 1.05},
             Case{"select 1 from t where n >= 1000 and n < 1200", 1.2},
             Case{"select 1 from t where 9000 <= n", 1.05},
             Case{"select 1 from t where n between 100 and 299", 1.2},
             Case{"select 1 from t where h = 7", 1.3},
             Case{"select 1 from t where h <> 7", 1.05},
             Case{"select 1 from t where h in (1, 2, 3, 500)", 1.5},
             Case{"select 1 from t where z is null", 1.01},
             Case{"select 1 from t where z is not null", 1.01},
             Case{"select 1 from t where z = 3", 1.3},
             Case{"select 1 from t where not (z = 3)", 1.1},
             Case{"select 1 from t where z = 3 or h < 10", 1.4},
             Case{"select 1 from t where s like '1%'", 1.6},
             Case{"select 1 from t where day < '2021-01-01'", 1.1},
             Case{"select 1 from t where extract(year from day) = 2021", 1.3},
             Case{"select 1 from t where f < 100", 1.3},
             Case{"select 1 from t where n = 20000", 1.01},
             Case{"select 1 from t where s = '7x' and h < 50", 1.6},
             Case{"select 1 from t join k on n = id", 1.1},
             Case{"select 1 from t join k on n = id where g = 3", 1.5},
             Case{"select 1 from t join k on h = g", 1.2},
             Case{"select 1 from t join k on n = id join k as l on t.n = l.id", 1.2},
             Case{"select 1 from t where n in (select id from k)", 1.1},
             Case{"select 1 from t where not exists (select 1 from k where id = n)", 1.05},
             Case{"select 1 from t left join k on n = id", 1.05},
             Case{"select 1 from t full join k on n = id", 1.4},
             Case{"select h, count(*) from t group by h", 1.05},
             Case{"select h, z, count(*) from t group by h, z", 10.1}, // they depend on each other
             Case{"select distinct extract(year from day) from t", 1.5},
             Case{"select h from t group by h having count(*) > 200", 1.01},
             Case{"select n from t union all select id from k", 1.01},
             Case{"select n from t order by n limit 10", 1.01},
         }) {
        auto result = connection.query(std::string("explain analyze ") + example.query);
        INFO(example.query << "\n" << (result ? "" : result.error().message));
        REQUIRE(result);
        const TracedStep& top = result->steps().front();
        INFO(top.estimated_rows << " for " << top.trace.rows);
        const double actual = std::max(static_cast<double>(top.trace.rows), 1.0);
        CHECK(std::max(top.estimated_rows / actual, actual / top.estimated_rows) <= example.most);
    }
}

TEST_CASE("wrong or missing statistics change plans and not results", "[optimiser]") {
    std::mt19937 random(13); // NOLINT(*-msc51-cpp): always the same numbers
    for (int round = 0; round < 3; ++round) {
        const std::mt19937 same = random;
        std::vector<std::vector<std::string>> results;
        for (const auto statistics :
             {opt::StatisticsUse::real, opt::StatisticsUse::none, opt::StatisticsUse::wrong}) {
            random = same;
            const Database database({.statistics = statistics});
            Connection connection(database);
            fill(connection, random, 20);
            std::vector<std::string> rows;
            for (const std::string& query : mixed_queries()) {
                INFO(query);
                auto result = connection.query(query);
                REQUIRE(result);
                std::ranges::move(sorted_rows(*result), std::back_inserter(rows));
            }
            results.push_back(std::move(rows));
        }
        CHECK(results[0] == results[1]);
        CHECK(results[0] == results[2]);
    }
}

TEST_CASE("the decision log names what each rule did", "[optimiser]") {
    const Database database;
    Connection connection(database);
    REQUIRE(connection.query("create table p as select 1 as id, date '2026-12-01' as day, 5 as unused"));
    REQUIRE(connection.query("create table q as select 1 as id, 'x' as name"));
    const std::string text =
        "select name from p, q\nwhere p.id = q.id\nand day > date '2026-12-01' - 180 order by "
        "name limit 3";
    const auto statement = sql::parse_one(text);
    REQUIRE(statement);
    auto plan = bind::bind_query(*std::get<sql::QueryPtr>(statement->node), text, database.catalogue());
    REQUIRE(plan);
    const auto optimised = opt::optimise(std::move(*plan), {.explain = true}, evaluate);
    REQUIRE(optimised);
    std::string log;
    for (const opt::RuleReport& report : optimised->decisions.rules) {
        CHECK(report.changes.empty() == report.before.empty());
        for (const opt::RuleChange& change : report.changes)
            log += std::format("{}: {}\n", report.rule->name, change.text);
    }
    CHECK(log ==
          "fold-constants: day > (DATE '2026-12-01' - CAST(180 AS BIGINT)) became day > DATE '2026-06-04'\n"
          "move-conditions: id = q.id is a key in the inner join of p and q\n"
          "move-conditions: day > DATE '2026-06-04' went from above the cross join of p and q to above the "
          "scan of p\n"
          "prune-columns: The scan of p reads 2 of 3 columns\n"
          "join-order: (p ⋈ q) became (q ⋈ p)\n"
          "top-rows: The sort keeps the first 3 rows and not all\n");
    REQUIRE(optimised->decisions.joins.size() == 1);
    const opt::JoinReport& joins = optimised->decisions.joins[0];
    CHECK(joins.algorithm == "dynamic programming");
    REQUIRE(joins.orders.size() == 2);
    CHECK(joins.orders[0].chosen);
    CHECK(joins.orders[1].written);
    CHECK_FALSE(joins.orders[1].reason.empty());
}

// Any text as SQL. Whatever the parser accepts has to be printed as SQL that
// it reads as the same tree. Queries are also planned, over empty tables and
// with all rules, but they do not run.
#include "engine/api/database.hpp"
#include "engine/bind/binder.hpp"
#include "engine/opt/rewrite.hpp"
#include "engine/sql/parser.hpp"
#include "engine/sql/print.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

[[noreturn]] void complain(const char* problem, const std::string& printed, const std::string& detail) {
    std::fprintf(stderr, "%s\n%s\n%s\n", problem, printed.c_str(), detail.c_str());
    std::abort();
}

/// The tables of the examples, without rows.
const quarry::storage::Catalogue& catalogue() {
    static const quarry::storage::Catalogue tables = [] {
        const quarry::Database database;
        quarry::Connection connection(database);
        const auto done = connection.run(
            "create table region (r_regionkey bigint, r_name varchar, r_comment varchar);"
            "create table nation (n_nationkey bigint, n_name varchar, n_regionkey bigint, n_comment varchar);"
            "create table supplier (s_suppkey bigint, s_name varchar, s_address varchar, s_nationkey bigint, "
            "s_phone varchar, s_acctbal decimal(15,2), s_comment varchar);"
            "create table customer (c_custkey bigint, c_name varchar, c_address varchar, c_nationkey bigint, "
            "c_phone varchar, c_acctbal decimal(15,2), c_mktsegment varchar, c_comment varchar);"
            "create table part (p_partkey bigint, p_name varchar, p_mfgr varchar, p_brand varchar, "
            "p_type varchar, p_size bigint, p_container varchar, p_retailprice decimal(15,2), "
            "p_comment varchar);"
            "create table partsupp (ps_partkey bigint, ps_suppkey bigint, ps_availqty bigint, "
            "ps_supplycost decimal(15,2), ps_comment varchar);"
            "create table orders (o_orderkey bigint, o_custkey bigint, o_orderstatus varchar, "
            "o_totalprice decimal(15,2), o_orderdate date, o_orderpriority varchar, o_clerk varchar, "
            "o_shippriority bigint, o_comment varchar);"
            "create table lineitem (l_orderkey bigint, l_partkey bigint, l_suppkey bigint, "
            "l_linenumber bigint, l_quantity decimal(15,2), l_extendedprice decimal(15,2), "
            "l_discount decimal(15,2), l_tax decimal(15,2), l_returnflag varchar, l_linestatus varchar, "
            "l_shipdate date, l_commitdate date, l_receiptdate date, l_shipinstruct varchar, "
            "l_shipmode varchar, l_comment varchar);"
            "create table t (a integer, b bigint, d decimal(6,1), f double, s varchar, flag boolean);"
            "create table l (id integer, k integer, s varchar); create table r (k integer, t varchar);"
            "create table empty_r (k integer, t varchar);"
            "create table o (id integer, k integer, v integer, s varchar);"
            "create table i (k integer, n integer, d decimal(2,1));"
            "create table clean (k integer, n integer); create table nothing (k integer, n integer);",
            [](const quarry::QueryResult&) {});
        if (!done)
            complain("the tables are missing", done.error().message, {});
        return database.catalogue();
    }();
    return tables;
}

/// The types of the result. Every column that a step uses has to come from its input.
std::vector<quarry::Type> plan(const quarry::sql::Query& query, std::string_view text,
                               const quarry::opt::Rules& rules) {
    auto plan = quarry::bind::bind_query(query, text, catalogue());
    if (!plan)
        return {}; // a mistake in the query
    plan = quarry::opt::rewrite(std::move(*plan), rules);
    if (!plan) {
        if (plan.error().code == quarry::ErrorCode::limit)
            return {};
        complain("a rule failed", print(query), plan.error().message);
    }
    if (quarry::bind::PlanText(**plan).lines(**plan).empty())
        complain("the plan has no steps", print(query), {});
    if (const auto placed = place_columns(**plan); !placed)
        complain("a column is lost", print(query), placed.error().message);
    std::vector<quarry::Type> types;
    for (const auto& column : (*plan)->columns)
        types.push_back(column.type);
    return types;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view text(reinterpret_cast<const char*>(data), size); // NOLINT(*-reinterpret-cast)
    const auto statements = quarry::sql::parse(text);
    if (!statements) {
        const auto& where = statements.error().where;
        if (where && (where->begin > where->end || where->end > size)) {
            complain("the place of the error is outside of the text", statements.error().message, {});
        }
        return 0;
    }
    for (const auto& statement : *statements) {
        if (const auto* query = std::get_if<quarry::sql::QueryPtr>(&statement.node)) {
            const auto with_rules = plan(**query, text, {});
            const auto without = plan(**query, text, {false, false, false, false});
            if (!with_rules.empty() && !without.empty() && with_rules != without)
                complain("a rule changes the types", print(statement), {});
        }
        const std::string printed = print(statement);
        const auto again = quarry::sql::parse_one(printed);
        if (!again) {
            // More parentheses than before can reach a limit, but nothing else may go wrong.
            if (again.error().code == quarry::ErrorCode::limit)
                continue;
            complain("the printed text is not accepted", printed, again.error().message);
        }
        if (const std::string second = print(*again); second != printed) {
            complain("the printed text has another meaning", printed, second);
        }
    }
    return 0;
}

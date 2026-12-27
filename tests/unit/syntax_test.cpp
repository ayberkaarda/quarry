#include "engine/sql/parser.hpp"
#include "engine/sql/syntax.hpp"

#include <catch2/catch_test_macros.hpp>

#include <format>
#include <string>
#include <string_view>
#include <variant>

using namespace quarry;

namespace {

/// One line for each node: its kind, its text and the part of the query.
std::string tree(std::string_view text) {
    const auto statement = sql::parse_one(text);
    REQUIRE(statement);
    std::string result;
    for (const sql::SyntaxNode& node : sql::syntax_of(*std::get<sql::QueryPtr>(statement->node))) {
        REQUIRE(node.where.begin < node.where.end);
        REQUIRE(node.where.end <= text.size());
        result += std::format("{}{}{}{} <{}>\n", std::string(node.depth, ' '), node.kind,
                              node.text.empty() ? "" : " ", node.text,
                              text.substr(node.where.begin, node.where.end - node.where.begin));
    }
    return result;
}

} // namespace

TEST_CASE("the syntax tree has every part with its place") {
    CHECK(tree("select a.x + 1 as y from t a where not a.b limit 2") ==
          "query <select a.x + 1 as y from t a where not a.b limit 2>\n"
          " select <select a.x + 1 as y from t a where not a.b>\n"
          "  result y <a.x + 1 as y>\n"
          "   operator + <a.x + 1>\n"
          "    column a.x <a.x>\n"
          "    number 1 <1>\n"
          "  from <t a>\n"
          "   table t AS a <t a>\n"
          "  where <not a.b>\n"
          "   operator NOT <not a.b>\n"
          "    column a.b <a.b>\n"
          " limit <2>\n"
          "  number 2 <2>\n");
}

TEST_CASE("the syntax tree has all kinds of parts") {
    const std::string all =
        tree("with w (a) as (select 1) select distinct *, w.*, count(*), sum(distinct a), "
             "case a when 1 then 'x' else null end, cast(a as decimal(9,2)), extract(year from d), -a, "
             "a is not null, a not between 1 and 2, a in (1, 2), a not in (select 1), exists (select 1), "
             "(select 2), s like 'a%', date '2026-01-01' + interval '3' month, true "
             "from w cross join (select 1) q left join t using (a) join u on u.a = w.a "
             "group by a having a > 1 union all select 1 order by a desc nulls first offset 1");
    for (const std::string_view part : {"query UNION ALL",
                                        "with w",
                                        "select DISTINCT",
                                        "all columns * ",
                                        "all columns w.*",
                                        "count(*)",
                                        "sum DISTINCT",
                                        "case <",
                                        "when <",
                                        "else <",
                                        "text x",
                                        "null NULL",
                                        "cast DECIMAL(9,2)",
                                        "extract YEAR",
                                        "operator - ",
                                        "IS NOT NULL",
                                        "NOT BETWEEN",
                                        "operator IN ",
                                        "NOT IN",
                                        "EXISTS",
                                        "subquery <",
                                        "subquery q",
                                        "LIKE",
                                        "interval 3 MONTH",
                                        "boolean true",
                                        "join CROSS",
                                        "join LEFT",
                                        "join INNER",
                                        "using a",
                                        "on <",
                                        "group by",
                                        "having",
                                        "order by DESC NULLS FIRST",
                                        "offset"}) {
        INFO(part << "\n" << all);
        CHECK(all.contains(part));
    }
}

TEST_CASE("long texts in the syntax tree are cut between two characters") {
    std::string text(59, 'a');
    for (int time = 0; time < 40; ++time)
        text += "\u00e9";
    CHECK(tree("select '" + text + "'").contains("text " + std::string(59, 'a') + "... <"));
}

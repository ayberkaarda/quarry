#pragma once

#include "engine/bind/expression.hpp"
#include "engine/storage/catalogue.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

/// What a query does, step by step. Every column that a step makes has a number
/// of its own in the whole plan, and expressions name columns by this number. So a
/// rule can move a step, a condition or a side of a join without touching the
/// expressions. `place_columns` turns the numbers into positions at the very end.
namespace quarry::bind {

struct PlanColumn {
    std::size_t id;
    std::string name;
    Type type;
};

/// One row without columns, for a SELECT without FROM.
struct OneRow {};

struct Scan {
    storage::TablePtr table;
    std::string alias;                // the name in the query
    std::vector<std::size_t> columns; // which columns of the table, one for each column of the step
    SourceRange where{};
};

/// Keeps the rows for which all conditions are true. A condition only sees rows
/// for which the ones before it are true.
struct Filter {
    std::vector<Expression> conditions;
};

struct Project {
    std::vector<Expression> expressions;
};

enum class AggregateFunction : std::uint8_t { count_rows, count, sum, average, minimum, maximum };

struct AggregateCall {
    AggregateFunction function;
    std::optional<Expression> argument; // not for count_rows
    bool distinct = false;
    Type type;
    SourceRange where;
    std::size_t id = 0;     // of the column with the result
    std::uint64_t hash = 0; // of the argument
};

/// Gives the groups and then the aggregates. Without groups there is always one
/// row. Without aggregates it is a DISTINCT.
struct Aggregate {
    std::vector<Expression> groups;
    std::vector<AggregateCall> calls;
};

struct SortKey {
    std::size_t column;
    bool descending;
    bool nulls_first;
    SourceRange where{};
};
/// Rows that are equal keep their order.
struct Sort {
    std::vector<SortKey> keys;
    std::optional<std::uint64_t> most; // nobody needs more rows than these
};

struct Limit {
    std::optional<std::uint64_t> count;
    std::uint64_t offset = 0;
    SourceRange where{};
};

/// All rows of the first input, then those of the second and so on. The columns
/// belong together by their position.
struct UnionAll {};

enum class JoinKind : std::uint8_t {
    inner,
    left,   // also the left rows without a partner, with nulls on the right side
    full,   // also the right rows without a partner
    semi,   // the left rows that have a partner
    anti,   // the left rows that have none
    single, // like left, but a second partner is an error: a subquery as a value
    mark,   // every left row, and whether it has a partner: EXISTS and IN as a value
};

/// Expressions over the left and the right side that have to be equal and not null.
struct JoinKey {
    Expression left;
    Expression right;
};

/// The first input is the left side, which probes. The second one is the right
/// side, from which the hash table is built. A RIGHT JOIN is a left join with the
/// sides exchanged. Rows are partners if the keys are equal and then all
/// conditions are true, in this order.
struct Join {
    JoinKind kind = JoinKind::inner;
    std::vector<JoinKey> keys;
    std::vector<Expression> conditions;
    /// For IN with `anti` and `mark`: the comparison with each partner. If it is
    /// true for none but null for one, the answer is unknown.
    std::optional<Expression> member;
    SourceRange where; // of the subquery, if it is one
};

struct Plan {
    std::variant<OneRow, Scan, Filter, Project, Aggregate, Sort, Limit, UnionAll, Join> node;
    std::vector<std::unique_ptr<Plan>> inputs;
    std::vector<PlanColumn> columns;
};
using PlanPtr = std::unique_ptr<Plan>;

/// Gives numbers to the columns of one plan.
class ColumnIds {
  public:
    std::size_t take() { return next_++; }
    [[nodiscard]] std::size_t next() const { return next_; }

  private:
    std::size_t next_ = 0;
};

[[nodiscard]] PlanPtr make_plan(decltype(Plan::node) node, PlanPtr input, std::vector<PlanColumn> columns);
/// The input itself if there is no condition.
[[nodiscard]] PlanPtr make_filter(PlanPtr input, std::vector<Expression> conditions);
/// `mark` is the column of a mark join.
[[nodiscard]] PlanPtr make_join(Join join, PlanPtr left, PlanPtr right, std::optional<PlanColumn> mark = {});
[[nodiscard]] Expression make_column(const PlanColumn& column, SourceRange where = {});

[[nodiscard]] bool has_column(const std::vector<PlanColumn>& columns, std::size_t id);
/// Sets the columns of a step that only passes on those of its inputs.
void update_columns(Plan& plan);

/// Calls `function` with every expression of this step, but not of its inputs.
// NOLINTBEGIN(misc-const-correctness): the function decides whether it changes them
template <class PlanType, class Function>
void for_each_expression(PlanType& plan, Function function) {
    if (auto* filter = std::get_if<Filter>(&plan.node)) {
        for (auto& condition : filter->conditions)
            function(condition);
    } else if (auto* project = std::get_if<Project>(&plan.node)) {
        for (auto& expression : project->expressions)
            function(expression);
    } else if (auto* aggregate = std::get_if<Aggregate>(&plan.node)) {
        for (auto& group : aggregate->groups)
            function(group);
        for (auto& call : aggregate->calls) {
            if (call.argument)
                function(*call.argument);
        }
    } else if (auto* join = std::get_if<Join>(&plan.node)) {
        for (auto& key : join->keys) {
            function(key.left);
            function(key.right);
        }
        for (auto& condition : join->conditions)
            function(condition);
        if (join->member)
            function(*join->member);
    }
}
// NOLINTEND(misc-const-correctness)

/// Calls `function` with every column in the expression.
template <class ExpressionType, class Function>
void for_each_column(ExpressionType& expression, Function&& function) {
    if (expression.operation == Operation::column)
        function(expression);
    for (auto& argument : expression.arguments)
        for_each_column(argument, function);
}

/// Puts expressions in the place of columns. Fails if the result becomes too large.
using Replacements = std::map<std::size_t, Expression>;
[[nodiscard]] Result<void> replace_columns(Expression& expression, const Replacements& replacements);

/// How deep a plan and the expressions in it may be. Everything that works on them
/// uses recursion, and the stack of a browser worker has 1 MB. The text of a query
/// has at most 500 levels, but casts and subqueries that become joins can add more.
inline constexpr std::size_t max_plan_depth = 1'000;
inline constexpr std::size_t max_expression_depth = 1'000;
/// Whoever builds plans or expressions that can be deeper than the query calls this.
[[nodiscard]] Result<void> check_depth(const Plan& plan);

/// The last step before a plan runs: `index` of every column becomes its position
/// in the input. For the conditions of a join the right side follows the left one.
[[nodiscard]] Result<void> place_columns(Plan& plan);

/// A step of a plan in words. The inputs of a step follow it and are one deeper.
struct PlanLine {
    std::string_view operation; // "scan", "inner join" and so on
    std::string text;           // the same with all details
    std::size_t depth = 0;
    /// The parts of the query that the step comes from, in their order. None contains another one.
    std::vector<SourceRange> places{};
};

/// Texts about a plan. A column keeps the name that it got first, so the plans before
/// and after a rule can be compared.
class PlanText {
  public:
    explicit PlanText(const Plan& plan);
    ~PlanText();
    PlanText(PlanText&&) noexcept;
    PlanText& operator=(PlanText&&) noexcept;
    PlanText(const PlanText&) = delete;
    PlanText& operator=(const PlanText&) = delete;

    /// Gives names to the columns that have none yet.
    void add(const Plan& plan);
    [[nodiscard]] std::string text(const Expression& expression) const;
    /// This step without its inputs.
    [[nodiscard]] PlanLine line(const Plan& step) const;
    /// One line for each step.
    [[nodiscard]] std::vector<PlanLine> lines(const Plan& plan) const;

  private:
    class Printer;
    std::unique_ptr<Printer> printer_;
};

} // namespace quarry::bind

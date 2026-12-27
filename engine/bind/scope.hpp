#pragma once

#include "engine/bind/plan.hpp"
#include "engine/sql/ast.hpp"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/// How single expressions are known_subqueries. Only for the binder.
namespace quarry::bind {

class QueryBinder;
struct Scope;

/// The tables of WITH that a query can see, the last one first.
struct CommonTables {
    const sql::CommonTable* table;
    const CommonTables* before;
    const Scope* outer;
    mutable bool used = false;
};

/// The columns that a name can mean.
/// An error about a name. `close` is one that could be meant, or empty.
[[nodiscard]] std::unexpected<Error> unknown_name(std::string message, std::string_view close,
                                                  SourceRange where);

struct Scope {
    struct Entry {
        std::string table; // empty for a column of no single table
        std::string name;
        std::size_t id;
        Type type;
        bool only_qualified = false; // a side of USING: only a.k and a.* mean it
    };
    std::vector<Entry> columns;
    const Scope* outer = nullptr; // of the query around a subquery
    const CommonTables* tables = nullptr;

    /// Empty if there is no such column here. The scopes around are not searched.
    [[nodiscard]] Result<std::optional<Expression>> find(const sql::ColumnName& name,
                                                         SourceRange where) const;
    [[nodiscard]] bool has_table(std::string_view name) const;
    /// Why there is no such column, with the name that was perhaps meant.
    [[nodiscard]] std::unexpected<Error> missing(const sql::ColumnName& name, SourceRange where) const;
};

/// A subquery that became a join, but is not yet part of a plan.
struct Subquery {
    PlanPtr plan;
    Join join;
    std::optional<PlanColumn> mark;
    /// How often the value is used. A name can stand for it more than once.
    std::shared_ptr<int> uses;
};

/// The values of subqueries that were known_subqueries before, because a name of the SELECT
/// list or a position can bring the same text again. The flag is `inside_aggregate`.
struct KnownSubquery {
    Expression value;
    std::shared_ptr<int> uses;
};
using KnownSubqueries = std::map<std::pair<const sql::Expression*, bool>, KnownSubquery>;

/// Binds the expressions of one clause.
struct ExpressionBinder {
    QueryBinder& queries;
    const Scope& scope;
    /// The clause for messages, for example "WHERE".
    std::string_view clause;
    /// Where subqueries are collected. They have to be joined to the plan that the
    /// expressions run on.
    std::vector<Subquery>& subqueries;
    /// Where aggregates are collected. Null: none are allowed here.
    std::vector<AggregateCall>* aggregates = nullptr;
    /// The same as `subqueries` for the arguments of aggregates.
    std::vector<Subquery>* argument_subqueries = nullptr;
    /// Names that the SELECT list gives, for ORDER BY, GROUP BY and HAVING. May be null.
    const std::vector<sql::SelectItem>* aliases = nullptr;
    KnownSubqueries* known_subqueries = nullptr;
    bool inside_aggregate = false;

    [[nodiscard]] Result<Expression> bind(const sql::Expression& expression);
    /// `what` needs the condition, for messages.
    [[nodiscard]] Result<Expression> bind_condition(const sql::Expression& expression, std::string_view what);

  private:
    [[nodiscard]] Result<Expression> bind_node(const sql::Expression& expression);
    [[nodiscard]] Result<Expression> subquery(const sql::Expression& expression);
    [[nodiscard]] Result<Expression> column(const sql::ColumnName& node, SourceRange where);
    [[nodiscard]] Result<Expression> unary(const sql::Unary& node, SourceRange where);
    [[nodiscard]] Result<Expression> binary(const sql::Binary& node, SourceRange where);
    /// Apart from `binary`, so that a deep expression needs little of the stack.
    [[nodiscard]] static Result<Expression> combine(sql::BinaryOperator op, Expression left, Expression right,
                                                    SourceRange where);
    [[nodiscard]] Result<Expression> add_interval(const sql::Expression& operand,
                                                  const sql::Interval& interval, bool subtract,
                                                  SourceRange where);
    [[nodiscard]] Result<Expression> choose(const sql::Case& node, SourceRange where);
    [[nodiscard]] Result<Expression> call(const sql::Call& node, SourceRange where);
    [[nodiscard]] Result<Expression> aggregate(AggregateFunction function, const sql::Call& node,
                                               SourceRange where);
    [[nodiscard]] Result<std::vector<Expression>>
    bind_all(const std::vector<sql::ExpressionPtr>& expressions);
};

[[nodiscard]] Expression make(Operation operation, Type type, SourceRange where,
                              std::vector<Expression> arguments);
[[nodiscard]] Expression make(Operation operation, Type type, SourceRange where, Expression argument);
[[nodiscard]] Expression make(Operation operation, Type type, SourceRange where, Expression left,
                              Expression right);

/// Gives the expressions their common type. A constant text becomes whatever the
/// others are, so that a date can be compared with '2026-12-31'.
[[nodiscard]] Result<Type> unify(std::span<Expression> expressions, std::string_view purpose);
/// Prepares the first expression to be compared with each of the others. No number is
/// too large for that, although 38 digits are not enough for a common type of a
/// DECIMAL(38,0) and a DECIMAL(38,38).
[[nodiscard]] Result<void> unify_to_compare(std::span<Expression> expressions);

} // namespace quarry::bind

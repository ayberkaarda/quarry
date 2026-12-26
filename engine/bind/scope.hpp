#pragma once

#include "engine/bind/plan.hpp"
#include "engine/sql/ast.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

/// How single expressions are bound. Only for the binder.
namespace quarry::bind {

/// The columns that a name can mean.
struct Scope {
    struct Entry {
        std::string table;
        std::string name;
        Type type;
    };
    std::vector<Entry> columns;

    [[nodiscard]] Result<Expression> find(const sql::ColumnName& name, SourceRange where) const;
};

/// Binds the expressions of one clause.
struct ExpressionBinder {
    const Scope& scope;
    /// The clause for messages, for example "WHERE".
    std::string_view clause;
    /// Where aggregates are collected. Null: none are allowed here.
    std::vector<AggregateCall>* aggregates = nullptr;
    /// Names that the SELECT list gives, for ORDER BY, GROUP BY and HAVING. May be null.
    const std::vector<sql::SelectItem>* aliases = nullptr;
    bool inside_aggregate = false;
    /// Levels of the expression above the part that is bound now.
    std::uint32_t above = 0;

    [[nodiscard]] Result<Expression> bind(const sql::Expression& expression);
    [[nodiscard]] Result<Expression> bind_condition(const sql::Expression& expression);

  private:
    [[nodiscard]] Result<Expression> bind_node(const sql::Expression& expression);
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

} // namespace quarry::bind

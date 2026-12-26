#pragma once

#include "engine/common/error.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

/// What a query says, before any name is looked up.
namespace quarry::sql {

struct Expression;
struct Query;
using ExpressionPtr = std::unique_ptr<Expression>;
using QueryPtr = std::unique_ptr<Query>;

struct Name {
    std::string text;
    SourceRange where;
};

/// As written, for example decimal(15,2).
struct TypeName {
    std::string name;
    std::vector<std::uint32_t> parameters;
    SourceRange where;
};

enum class LiteralKind : std::uint8_t { null, boolean, integer, decimal, real, string };

struct Literal {
    LiteralKind kind;
    std::string text; // of a boolean: true or false
};

enum class DateField : std::uint8_t { year, month, day, hour, minute, second };

struct Interval {
    std::int64_t count;
    DateField unit;
};

struct ColumnName {
    std::optional<Name> table;
    Name column;
};

struct Star {
    std::optional<Name> table;
};

enum class UnaryOperator : std::uint8_t { negate, logical_not };

struct Unary {
    UnaryOperator op;
    ExpressionPtr operand;
};

enum class BinaryOperator : std::uint8_t {
    logical_or,
    logical_and,
    equal,
    not_equal,
    less,
    less_equal,
    greater,
    greater_equal,
    add,
    subtract,
    concatenate,
    multiply,
    divide,
    modulo,
};

struct Binary {
    BinaryOperator op;
    ExpressionPtr left;
    ExpressionPtr right;
};

struct IsNull {
    ExpressionPtr operand;
    bool negated;
};

struct Between {
    ExpressionPtr operand;
    ExpressionPtr low;
    ExpressionPtr high;
    bool negated;
};

struct InList {
    ExpressionPtr operand;
    std::vector<ExpressionPtr> items;
    bool negated;
};

struct InQuery {
    ExpressionPtr operand;
    QueryPtr query;
    bool negated;
};

struct Exists {
    QueryPtr query;
};

struct ScalarQuery {
    QueryPtr query;
};

struct Like {
    ExpressionPtr operand;
    ExpressionPtr pattern;
    bool negated;
};

struct Case {
    struct Branch {
        ExpressionPtr condition;
        ExpressionPtr result;
    };
    ExpressionPtr operand; // may be null
    std::vector<Branch> branches;
    ExpressionPtr otherwise; // may be null
};

struct Cast {
    ExpressionPtr operand;
    TypeName type;
};

struct Extract {
    DateField field;
    ExpressionPtr operand;
};

struct Call {
    Name function;
    std::vector<ExpressionPtr> arguments;
    bool distinct;
    bool star; // count(*)
};

struct Expression {
    using Node = std::variant<Literal, Interval, ColumnName, Star, Unary, Binary, IsNull, Between, InList,
                              InQuery, Exists, ScalarQuery, Like, Case, Cast, Extract, Call>;
    Node node;
    SourceRange where;
    std::uint32_t depth = 1; // levels of the tree from here down
};

struct TableReference;
using TableReferencePtr = std::unique_ptr<TableReference>;

struct NamedTable {
    Name name;
};

struct DerivedTable {
    QueryPtr query;
};

enum class JoinKind : std::uint8_t { inner, left, right, full, cross };

struct Join {
    JoinKind kind;
    TableReferencePtr left;
    TableReferencePtr right;
    ExpressionPtr condition;      // null for a cross join and with columns
    std::vector<Name> using_list; // JOIN ... USING (columns)
};

struct TableReference {
    std::variant<NamedTable, DerivedTable, Join> node;
    std::optional<Name> alias;
    std::vector<Name> column_aliases;
    SourceRange where;
};

struct SelectItem {
    ExpressionPtr expression;
    std::optional<Name> alias;
};

struct Select {
    bool distinct = false;
    std::vector<SelectItem> items;
    std::vector<TableReferencePtr> from;
    ExpressionPtr where;
    std::vector<ExpressionPtr> group_by;
    ExpressionPtr having;
    SourceRange range;
};

struct OrderItem {
    ExpressionPtr expression;
    bool descending = false;
    std::optional<bool> nulls_first; // empty: nulls are last
};

struct CommonTable {
    Name name;
    std::vector<Name> columns;
    QueryPtr query;
};

struct Query {
    std::vector<CommonTable> with;
    std::vector<Select> selects; // more than one: joined with UNION ALL
    std::vector<OrderItem> order_by;
    ExpressionPtr limit;
    ExpressionPtr offset;
    SourceRange where;
};

struct ColumnDefinition {
    Name name;
    TypeName type;
};

struct CreateTable {
    Name name;
    std::vector<ColumnDefinition> columns; // empty with a query
    QueryPtr query;
};

struct DropTable {
    Name name;
    bool if_exists;
};

struct CopyFrom {
    Name table;
    std::string path;
    bool header = false;
    char delimiter = ',';
    SourceRange path_where;
};

struct Explain {
    enum class Output : std::uint8_t {
        plan,   // the steps as a table
        orders, // the orders of the joins that were looked at
        json,   // the plan and all decisions
    };
    bool analyze;
    QueryPtr query;
    Output output = Output::plan;
};

struct Statement {
    std::variant<QueryPtr, CreateTable, DropTable, CopyFrom, Explain> node;
};

} // namespace quarry::sql

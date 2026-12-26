#pragma once

#include "engine/bind/expression.hpp"
#include "engine/storage/catalogue.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

/// What a query does, step by step, without saying how. Every node knows the
/// columns that it gives to the node above. Joins and subqueries will be more
/// kinds of nodes with two inputs.
namespace quarry::bind {

/// One row without columns, for a SELECT without FROM.
struct OneRow {};

struct Scan {
    storage::TablePtr table;
};

struct Filter {
    Expression condition;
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
};
/// Rows that are equal keep their order.
struct Sort {
    std::vector<SortKey> keys;
};

struct Limit {
    std::optional<std::uint64_t> count;
    std::uint64_t offset = 0;
};

/// All rows of the first input, then those of the second and so on.
struct UnionAll {};

struct Plan {
    std::variant<OneRow, Scan, Filter, Project, Aggregate, Sort, Limit, UnionAll> node;
    std::vector<std::unique_ptr<Plan>> inputs;
    std::vector<ColumnInfo> columns;
};
using PlanPtr = std::unique_ptr<Plan>;

} // namespace quarry::bind

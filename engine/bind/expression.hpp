#pragma once

#include "engine/common/error.hpp"
#include "engine/common/vector.hpp"
#include "engine/sql/ast.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace quarry::bind {

enum class Operation : std::uint8_t {
    constant, // `value`
    column,   // the column with the number `index`; when the plan runs, its position in the input
    cast,     // with `count` 1 a number that is too large becomes the largest one, see unify_to_compare
    // Both sides have the same type, but decimals keep their own digits after the point.
    // So an error can show the values as they are in the query.
    add,
    subtract,
    multiply,
    divide, // of DOUBLE
    modulo,
    negate,
    absolute,
    round, // DOUBLE, with `count` digits after the point
    floor,
    ceiling,
    square_root,
    equal,
    not_equal,
    less,
    less_equal,
    greater,
    greater_equal,
    logical_and,
    logical_or,
    logical_not,
    is_null,
    between, // value, low, high; like in_list and match, its decimals can have different types
    in_list, // value, items
    like,
    choose, // CASE: conditions and results in turn, then the result of ELSE
    match,  // CASE x: like choose, but begins with x, and values take the place of the conditions
    coalesce,
    null_if,
    concatenate,
    length,
    lower,
    upper,
    trim,
    substring, // text, begin, and perhaps length
    extract,   // `field`
    add_days,
    days_between,
    add_interval, // `count` times `field`
};

/// An expression with all names and types known. Casts are explicit.
struct Expression {
    Operation operation = Operation::constant;
    Type type;
    SourceRange where;
    std::vector<Expression> arguments;
    Vector value; // of a constant
    std::size_t index = 0;
    std::int64_t count = 0;
    sql::DateField field = sql::DateField::year;

    /// Whether both always give the same value. The place in the query does not matter.
    [[nodiscard]] bool same(const Expression& other) const;
    /// Equal for expressions that are the same. Goes through the whole tree, so
    /// whoever compares many expressions keeps it.
    [[nodiscard]] std::uint64_t hash() const;
    /// The hash if those of the arguments are known.
    [[nodiscard]] std::uint64_t hash_with(std::span<const std::uint64_t> hashes) const;
};

[[nodiscard]] Expression make_column(std::size_t index, Type type, SourceRange where);
[[nodiscard]] Expression make_constant(Vector value, SourceRange where);
/// `parts` with AND or OR between them, in this order. The tree is as flat as
/// possible, so thousands of parts need only a few levels.
[[nodiscard]] Expression combine(std::vector<Expression> parts, Operation operation);

/// How many levels an expression has. Counts no further than `most` + 1.
[[nodiscard]] std::size_t depth_of(const Expression& expression, std::size_t most);

/// Whether CAST can turn values of one type into another. It may still fail for
/// a single value.
[[nodiscard]] bool can_cast(const Type& from, const Type& to);
/// The type that both sides of a comparison, or all results of a CASE, get.
/// Empty if there is none.
[[nodiscard]] std::optional<Type> common_type(const Type& a, const Type& b);
/// The digits of a whole number as a DECIMAL.
[[nodiscard]] Type as_decimal(const Type& type);

/// Changes the type. A constant text is read at once, so a mistake in it is
/// found before the query runs. For casts that the binder adds, as in
/// day < '2026-12-31'.
[[nodiscard]] Result<Expression> cast(Expression operand, const Type& type, SourceRange where);
/// A cast that is not written in the query. It has the place of its operand.
[[nodiscard]] Result<Expression> cast(Expression operand, const Type& type);
/// A cast that is written in the query. If a constant text cannot be read, that
/// is an error only when a row needs the value, as for every other operand.
[[nodiscard]] Result<Expression> written_cast(Expression operand, const Type& type, SourceRange where);

} // namespace quarry::bind

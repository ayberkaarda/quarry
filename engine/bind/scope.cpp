#include "engine/bind/query_binder.hpp"

#include "engine/common/text.hpp"
#include "engine/sql/parser.hpp"
#include "engine/sql/print.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <span>
#include <utility>

namespace quarry::bind {

namespace {

template <class... Functions>
struct Overloaded : Functions... {
    using Functions::operator()...;
};

constexpr Type boolean{TypeId::boolean};
constexpr Type integer{TypeId::integer};
constexpr Type bigint{TypeId::bigint};
constexpr Type real{TypeId::real};
constexpr Type varchar{TypeId::varchar};

bool is_text_constant(const Expression& expression) {
    return expression.operation == Operation::constant && expression.type.is(TypeId::varchar);
}

Result<Expression> expect(Expression expression, TypeId id, std::string_view what) {
    if (expression.type.is(id))
        return expression;
    const SourceRange where = expression.where;
    if (expression.type.is(TypeId::null) || is_text_constant(expression)) {
        return cast(std::move(expression), Type{id}, where);
    }
    return fail(
        ErrorCode::binding,
        std::format("{} needs {} and not {}", what, Type{id}.to_string(), expression.type.to_string()), {},
        where);
}

/// A number that arithmetic can use. NULL becomes an INTEGER.
Result<Expression> expect_number(Expression expression, std::string_view what) {
    if (expression.type.is_number())
        return expression;
    const SourceRange where = expression.where;
    if (expression.type.is(TypeId::null))
        return cast(std::move(expression), integer, where);
    return fail(ErrorCode::binding,
                std::format("{} needs a number and not {}", what, expression.type.to_string()),
                expression.type.is(TypeId::varchar) ? "use CAST to read the text as a number" : "", where);
}

Result<Expression> literal(const sql::Literal& node, SourceRange where) {
    switch (node.kind) {
    case sql::LiteralKind::null:
        return make_constant(Vector::null(Type{}), where);
    case sql::LiteralKind::boolean:
        return make_constant(Vector::constant(boolean, static_cast<std::uint8_t>(node.text == "true")),
                             where);
    case sql::LiteralKind::string:
        return make_constant(Vector::text(node.text), where);
    case sql::LiteralKind::real: {
        const auto value = read_value<double>(node.text, real);
        if (!value)
            return fail(ErrorCode::overflow, std::format("{} does not fit in DOUBLE", node.text), {}, where);
        return make_constant(Vector::constant(real, *value), where);
    }
    case sql::LiteralKind::integer:
        if (const auto value = read_value<std::int32_t>(node.text, integer)) {
            return make_constant(Vector::constant(integer, *value), where);
        }
        if (const auto value = read_value<std::int64_t>(node.text, bigint)) {
            return make_constant(Vector::constant(bigint, *value), where);
        }
        break;
    case sql::LiteralKind::decimal:
        break;
    }
    const std::size_t point = node.text.find('.');
    const std::size_t scale = point == std::string::npos ? 0 : node.text.size() - point - 1;
    const auto digits = static_cast<std::size_t>(std::ranges::count_if(
        node.text, [](char character) { return character >= '0' && character <= '9'; }));
    if (digits > max_decimal_width) {
        return fail(ErrorCode::overflow,
                    std::format("this number has {} digits, but at most 38 are possible", digits),
                    "write it with an exponent to get a DOUBLE", where);
    }
    const Type type = Type::decimal(static_cast<std::uint8_t>(digits), static_cast<std::uint8_t>(scale));
    QUARRY_TRY(result, cast(make_constant(Vector::text(node.text), where), type, where));
    return result;
}

struct Function {
    std::string_view name;
    std::size_t least;
    std::size_t most;
    std::string_view usage;
};
constexpr std::size_t any_number = 1'000;
constexpr auto functions = std::to_array<Function>({
    {"abs", 1, 1, "abs(number)"},
    {"avg", 1, 1, "avg(number)"},
    {"ceil", 1, 1, "ceil(number)"},
    {"ceiling", 1, 1, "ceiling(number)"},
    {"coalesce", 1, any_number, "coalesce(value, ...)"},
    {"count", 1, 1, "count(*) or count(value)"},
    {"day", 1, 1, "day(date)"},
    {"floor", 1, 1, "floor(number)"},
    {"length", 1, 1, "length(text)"},
    {"lower", 1, 1, "lower(text)"},
    {"max", 1, 1, "max(value)"},
    {"min", 1, 1, "min(value)"},
    {"mod", 2, 2, "mod(number, number)"},
    {"month", 1, 1, "month(date)"},
    {"nullif", 2, 2, "nullif(value, value)"},
    {"round", 1, 2, "round(number, digits after the point)"},
    {"sqrt", 1, 1, "sqrt(number)"},
    {"substr", 2, 3, "substr(text, begin, length)"},
    {"substring", 2, 3, "substring(text, begin, length)"},
    {"sum", 1, 1, "sum(number)"},
    {"trim", 1, 1, "trim(text)"},
    {"upper", 1, 1, "upper(text)"},
    {"year", 1, 1, "year(date)"},
});

std::optional<AggregateFunction> aggregate_function(std::string_view name) {
    if (name == "count")
        return AggregateFunction::count;
    if (name == "sum")
        return AggregateFunction::sum;
    if (name == "avg")
        return AggregateFunction::average;
    if (name == "min")
        return AggregateFunction::minimum;
    if (name == "max")
        return AggregateFunction::maximum;
    return std::nullopt;
}

Result<Expression> arithmetic(sql::BinaryOperator op, Expression left, Expression right, SourceRange where) {
    const std::string what = std::format("the operator {}", sql::symbol(op));
    QUARRY_ASSIGN(left, expect_number(std::move(left), what));
    QUARRY_ASSIGN(right, expect_number(std::move(right), what));
    const auto as = [&](Operation operation, const Type& operand, const Type& type) -> Result<Expression> {
        QUARRY_ASSIGN(left, cast(std::move(left), operand));
        QUARRY_ASSIGN(right, cast(std::move(right), operand));
        return make(operation, type, where, std::move(left), std::move(right));
    };
    if (op == sql::BinaryOperator::divide)
        return as(Operation::divide, real, real);
    const Type common = common_type(left.type, right.type).value_or(real);
    // Decimals keep their digits after the point and only get the same size in memory.
    const auto keep_digits = [&](Operation operation, const Type& type) -> Result<Expression> {
        const bool small = type.width <= max_short_decimal_width;
        const std::uint8_t room = small ? max_short_decimal_width : max_decimal_width;
        for (Expression* const side : {&left, &right}) {
            const Type wide = Type::decimal(room, as_decimal(side->type).scale);
            QUARRY_ASSIGN(*side, cast(std::move(*side), wide));
        }
        return make(operation, type, where, std::move(left), std::move(right));
    };
    if (op == sql::BinaryOperator::modulo) {
        return common.is(TypeId::decimal) ? keep_digits(Operation::modulo, common)
                                          : as(Operation::modulo, common, common);
    }
    const Operation operation = op == sql::BinaryOperator::add        ? Operation::add
                                : op == sql::BinaryOperator::subtract ? Operation::subtract
                                                                      : Operation::multiply;
    if (!common.is(TypeId::decimal))
        return as(operation, common, common);

    const Type x = as_decimal(left.type);
    const Type y = as_decimal(right.type);
    const int widest = std::max(x.width, y.width);
    const bool product = operation == Operation::multiply;
    const int scale = product ? x.scale + y.scale : std::max(x.scale, y.scale);
    int width = product ? x.width + y.width : std::max(x.width - x.scale, y.width - y.scale) + scale + 1;
    // A product stays in 64 bits if both sides do. Every result is checked against its width.
    if (product && width > max_short_decimal_width && widest <= max_short_decimal_width &&
        scale < max_short_decimal_width) {
        width = max_short_decimal_width;
    }
    width = std::min<int>(width, max_decimal_width);
    if (scale > width) {
        return fail(ErrorCode::binding,
                    std::format("the product of {} and {} has more than 38 digits after the point",
                                x.to_string(), y.to_string()),
                    "cast one side to a DECIMAL with fewer digits after the point, or to DOUBLE", where);
    }
    return keep_digits(operation,
                       Type::decimal(static_cast<std::uint8_t>(width), static_cast<std::uint8_t>(scale)));
}

} // namespace

Expression make(Operation operation, Type type, SourceRange where, std::vector<Expression> arguments) {
    Expression result;
    result.operation = operation;
    result.type = type;
    result.where = where;
    result.arguments = std::move(arguments);
    return result;
}
Expression make(Operation operation, Type type, SourceRange where, Expression argument) {
    Expression result = make(operation, type, where, std::vector<Expression>());
    result.arguments.push_back(std::move(argument));
    return result;
}
Expression make(Operation operation, Type type, SourceRange where, Expression left, Expression right) {
    Expression result = make(operation, type, where, std::move(left));
    result.arguments.push_back(std::move(right));
    return result;
}

namespace {

Result<Type> common_type_of(std::span<const Expression> expressions, std::string_view purpose) {
    Type type;
    bool any_text = false;
    for (const Expression& expression : expressions) {
        if (is_text_constant(expression)) {
            any_text = true;
            continue;
        }
        const auto common = common_type(type, expression.type);
        if (!common) {
            return fail(ErrorCode::binding,
                        std::format("{} and {} {}", type.to_string(), expression.type.to_string(), purpose),
                        "use CAST to give both the same type", expression.where);
        }
        type = *common;
    }
    if (any_text && type.is(TypeId::null))
        type = varchar;
    return type;
}

} // namespace

Result<Type> unify(std::span<Expression> expressions, std::string_view purpose) {
    QUARRY_TRY_CONST(type, common_type_of(expressions, purpose));
    for (Expression& expression : expressions)
        QUARRY_ASSIGN(expression, cast(std::move(expression), type));
    return type;
}

Result<void> unify_to_compare(std::span<Expression> expressions) {
    QUARRY_TRY_CONST(type, common_type_of(expressions, "cannot be compared"));
    const auto exact = [](const Type& side) { return side.is_whole() || side.is(TypeId::decimal); };
    const auto too_large = [&](const Expression& expression) {
        const Type side = as_decimal(expression.type);
        return side.is(TypeId::decimal) && side.width - side.scale > type.width - type.scale;
    };
    const bool wide = type.is(TypeId::decimal) && std::ranges::any_of(expressions, too_large);
    for (Expression& expression : expressions) {
        const bool changes = exact(expression.type) && expression.type != type;
        // With more than two, the first one needs another type for each of the others.
        if (wide && changes && expressions.size() > 2)
            continue;
        QUARRY_ASSIGN(expression, cast(std::move(expression), type));
        // Of two sides, one has as many digits after the point as the common type, so it
        // always fits. If the other one does not fit, it is further from zero than every
        // value of that side, and so is the largest number.
        if (wide && changes && expression.operation == Operation::cast)
            expression.count = 1;
    }
    return {};
}

Result<std::optional<Expression>> Scope::find(const sql::ColumnName& name, SourceRange where) const {
    std::optional<std::size_t> found;
    for (std::size_t index = 0; index < columns.size(); ++index) {
        const Entry& entry = columns[index];
        if (name.table ? !same_name(entry.table, name.table->text) : entry.only_qualified)
            continue;
        if (!same_name(entry.name, name.column.text))
            continue;
        if (found) {
            const std::string& first = columns[*found].table;
            return fail(ErrorCode::binding, std::format("{} can mean more than one column", name.column.text),
                        first.empty() || same_name(first, entry.table)
                            ? "give the columns different names"
                            : std::format("write {}.{} or {}.{}", first, name.column.text, entry.table,
                                          name.column.text),
                        where);
        }
        found = index;
    }
    if (!found)
        return std::nullopt;
    return make_column(columns[*found].id, columns[*found].type, where);
}

bool Scope::has_table(std::string_view name) const {
    return std::ranges::any_of(columns, [&](const Entry& entry) { return same_name(entry.table, name); });
}

std::unexpected<Error> unknown_name(std::string message, std::string_view close, SourceRange where) {
    auto error = fail(ErrorCode::binding, std::move(message),
                      close.empty() ? "" : std::format("did you mean {}?", close), where);
    if (!close.empty())
        error.error().details =
            std::make_shared<const ErrorDetails>(ErrorDetails{.replacement = sql::name_text(close)});
    return error;
}

std::unexpected<Error> Scope::missing(const sql::ColumnName& name, SourceRange where) const {
    if (columns.empty()) {
        return fail(ErrorCode::binding,
                    std::format("there is no column {}, because there is no FROM", name.column.text),
                    "texts are written in single quotes", where);
    }
    std::vector<std::string_view> candidates;
    if (name.table && !has_table(name.table->text)) {
        for (const Entry& entry : columns)
            candidates.push_back(entry.table);
        const std::string_view close = closest_name(name.table->text, candidates);
        return unknown_name(std::format("there is no table {} in this query", name.table->text), close,
                            name.table->where);
    }
    for (const Entry& entry : columns)
        candidates.push_back(entry.name);
    const std::string_view close = closest_name(name.column.text, candidates);
    auto error =
        unknown_name(std::format("there is no column {}", name.column.text), close, name.column.where);
    if (close.empty()) {
        std::string& hint = error.error().hint;
        hint = "the columns are ";
        static constexpr std::size_t shown = 10;
        for (std::size_t index = 0; index < std::min(shown, candidates.size()); ++index) {
            hint += (index == 0 ? "" : ", ") + std::string(candidates[index]);
        }
        if (candidates.size() > shown)
            hint += " and others";
    }
    return error;
}

Result<Expression> ExpressionBinder::bind(const sql::Expression& expression) {
    const QueryBinder::Level level(queries, 1);
    QUARRY_CHECK(queries.check_level(expression.where));
    return bind_node(expression);
}

Result<Expression> ExpressionBinder::bind_node(const sql::Expression& expression) {
    const SourceRange where = expression.where;
    const auto unsupported = [&](std::string_view what, std::string_view hint = {}) {
        return fail(ErrorCode::unsupported, std::format("{} not supported", what), std::string(hint), where);
    };
    return std::visit(
        Overloaded{
            [&](const sql::Literal& node) -> Result<Expression> { return literal(node, where); },
            [&](const sql::Interval&) -> Result<Expression> {
                return unsupported("an interval alone is", "add it to a date or take it from one");
            },
            [&](const sql::ColumnName& node) -> Result<Expression> { return column(node, where); },
            [&](const sql::Star&) -> Result<Expression> {
                return fail(ErrorCode::binding, "* can only stand alone in the SELECT list or in count(*)",
                            {}, where);
            },
            [&](const sql::Unary& node) -> Result<Expression> { return unary(node, where); },
            [&](const sql::Binary& node) -> Result<Expression> { return binary(node, where); },
            [&](const sql::IsNull& node) -> Result<Expression> {
                QUARRY_TRY(operand, bind(*node.operand));
                Expression result = make(Operation::is_null, boolean, where, std::move(operand));
                if (!node.negated)
                    return result;
                return make(Operation::logical_not, boolean, where, std::move(result));
            },
            [&](const sql::Between& node) -> Result<Expression> {
                std::vector<Expression> arguments;
                for (const auto* part : {&node.operand, &node.low, &node.high}) {
                    QUARRY_TRY(argument, bind(**part));
                    arguments.push_back(std::move(argument));
                }
                QUARRY_CHECK(unify_to_compare(arguments));
                Expression result = make(Operation::between, boolean, where, std::move(arguments));
                if (!node.negated)
                    return result;
                return make(Operation::logical_not, boolean, where, std::move(result));
            },
            [&](const sql::InList& node) -> Result<Expression> {
                std::vector<Expression> arguments;
                QUARRY_TRY(operand, bind(*node.operand));
                arguments.push_back(std::move(operand));
                for (const auto& item : node.items) {
                    QUARRY_TRY(argument, bind(*item));
                    arguments.push_back(std::move(argument));
                }
                QUARRY_CHECK(unify_to_compare(arguments));
                Expression result = make(Operation::in_list, boolean, where, std::move(arguments));
                if (!node.negated)
                    return result;
                return make(Operation::logical_not, boolean, where, std::move(result));
            },
            [&](const sql::InQuery& /*node*/) -> Result<Expression> { return subquery(expression); },
            [&](const sql::Exists& /*node*/) -> Result<Expression> { return subquery(expression); },
            [&](const sql::ScalarQuery& /*node*/) -> Result<Expression> { return subquery(expression); },
            [&](const sql::Like& node) -> Result<Expression> {
                QUARRY_TRY(operand, bind(*node.operand));
                QUARRY_TRY(pattern, bind(*node.pattern));
                QUARRY_ASSIGN(operand, expect(std::move(operand), TypeId::varchar, "LIKE"));
                QUARRY_ASSIGN(pattern, expect(std::move(pattern), TypeId::varchar, "LIKE"));
                Expression result =
                    make(Operation::like, boolean, where, std::move(operand), std::move(pattern));
                if (!node.negated)
                    return result;
                return make(Operation::logical_not, boolean, where, std::move(result));
            },
            [&](const sql::Case& node) -> Result<Expression> { return choose(node, where); },
            [&](const sql::Cast& node) -> Result<Expression> {
                auto type = Type::from_name(node.type.name, node.type.parameters);
                if (!type) {
                    type.error().where = node.type.where;
                    return std::unexpected(std::move(type.error()));
                }
                QUARRY_TRY(operand, bind(*node.operand));
                return written_cast(std::move(operand), *type, where);
            },
            [&](const sql::Extract& node) -> Result<Expression> {
                QUARRY_TRY(operand, bind(*node.operand));
                if (!operand.type.is(TypeId::timestamp)) {
                    QUARRY_ASSIGN(operand, expect(std::move(operand), TypeId::date, "EXTRACT"));
                }
                Expression result = make(Operation::extract, bigint, where, std::move(operand));
                result.field = node.field;
                return result;
            },
            [&](const sql::Call& node) -> Result<Expression> { return call(node, where); },
        },
        expression.node);
}

Result<Expression> ExpressionBinder::bind_condition(const sql::Expression& expression,
                                                    std::string_view what) {
    QUARRY_TRY(result, bind(expression));
    return expect(std::move(result), TypeId::boolean, what);
}

Result<Expression> ExpressionBinder::subquery(const sql::Expression& expression) {
    const std::pair key(&expression, inside_aggregate);
    if (known_subqueries != nullptr) {
        if (const auto found = known_subqueries->find(key); found != known_subqueries->end()) {
            ++*found->second.uses;
            return found->second.value;
        }
    }
    QUARRY_TRY(value, queries.subquery(expression, *this));
    // What is computed after the join becomes a part of the expression around the subquery.
    QUARRY_CHECK(queries.check_level(expression.where, depth_of(value, sql::max_depth)));
    if (known_subqueries != nullptr && !subqueries.empty())
        known_subqueries->emplace(key, KnownSubquery{value, subqueries.back().uses});
    return value;
}

Result<Expression> ExpressionBinder::column(const sql::ColumnName& node, SourceRange where) {
    QUARRY_TRY(found, scope.find(node, where));
    if (found)
        return std::move(*found);
    if (!node.table && aliases != nullptr) {
        for (const sql::SelectItem& item : *aliases) {
            if (!item.alias || !same_name(item.alias->text, node.column.text))
                continue;
            // The expression behind the name cannot use such names itself.
            ExpressionBinder inner = *this;
            inner.aliases = nullptr;
            return inner.bind(*item.expression);
        }
    }
    // A table hides the one with the same name in the query around.
    const bool hidden = node.table && scope.has_table(node.table->text);
    for (const Scope* outer = scope.outer; outer != nullptr && !hidden; outer = outer->outer) {
        QUARRY_ASSIGN(found, outer->find(node, where));
        if (found)
            return std::move(*found);
        if (node.table && outer->has_table(node.table->text))
            return outer->missing(node, where);
    }
    return scope.missing(node, where);
}

Result<Expression> ExpressionBinder::unary(const sql::Unary& node, SourceRange where) {
    QUARRY_TRY(operand, bind(*node.operand));
    if (node.op == sql::UnaryOperator::logical_not) {
        QUARRY_ASSIGN(operand, expect(std::move(operand), TypeId::boolean, "NOT"));
        return make(Operation::logical_not, boolean, where, std::move(operand));
    }
    QUARRY_ASSIGN(operand, expect_number(std::move(operand), "the operator -"));
    const Type type = operand.type;
    return make(Operation::negate, type, where, std::move(operand));
}

Result<Expression> ExpressionBinder::add_interval(const sql::Expression& operand,
                                                  const sql::Interval& interval, bool subtract,
                                                  SourceRange where) {
    QUARRY_TRY(date, bind(operand));
    if (!date.type.is(TypeId::date) && !date.type.is(TypeId::timestamp) && !date.type.is(TypeId::null)) {
        return fail(ErrorCode::binding,
                    std::format("an interval can be added to a DATE or TIMESTAMP and not to {}",
                                date.type.to_string()),
                    {}, where);
    }
    const Type timestamp{TypeId::timestamp};
    QUARRY_ASSIGN(date, cast(std::move(date), timestamp, where));
    Expression result = make(Operation::add_interval, timestamp, where, std::move(date));
    if (interval.count == INT64_MIN)
        return fail(ErrorCode::overflow, "this interval is too long", {}, where);
    result.count = subtract ? -interval.count : interval.count;
    result.field = interval.unit;
    return result;
}

Result<Expression> ExpressionBinder::binary(const sql::Binary& node, SourceRange where) {
    using enum sql::BinaryOperator;
    const bool sum = node.op == add || node.op == subtract;
    if (sum) {
        if (const auto* interval = std::get_if<sql::Interval>(&node.right->node)) {
            return add_interval(*node.left, *interval, node.op == subtract, where);
        }
        if (const auto* interval = std::get_if<sql::Interval>(&node.left->node); interval && node.op == add) {
            return add_interval(*node.right, *interval, false, where);
        }
    }
    QUARRY_TRY(left, bind(*node.left));
    QUARRY_TRY(right, bind(*node.right));
    return combine(node.op, std::move(left), std::move(right), where);
}

Result<Expression> ExpressionBinder::combine(sql::BinaryOperator op, Expression left, Expression right,
                                             SourceRange where) {
    using enum sql::BinaryOperator;
    const bool sum = op == add || op == subtract;
    switch (op) {
    case logical_or:
    case logical_and: {
        const bool both = op == logical_and;
        const std::string_view what = both ? "AND" : "OR";
        QUARRY_ASSIGN(left, expect(std::move(left), TypeId::boolean, what));
        QUARRY_ASSIGN(right, expect(std::move(right), TypeId::boolean, what));
        return make(both ? Operation::logical_and : Operation::logical_or, boolean, where, std::move(left),
                    std::move(right));
    }
    case equal:
    case not_equal:
    case less:
    case less_equal:
    case greater:
    case greater_equal: {
        std::vector<Expression> sides;
        sides.push_back(std::move(left));
        sides.push_back(std::move(right));
        if (auto done = unify_to_compare(sides); !done) {
            if (done.error().code == ErrorCode::binding)
                done.error().where = where;
            return std::unexpected(std::move(done.error()));
        }
        const Operation operation = op == equal        ? Operation::equal
                                    : op == not_equal  ? Operation::not_equal
                                    : op == less       ? Operation::less
                                    : op == less_equal ? Operation::less_equal
                                    : op == greater    ? Operation::greater
                                                       : Operation::greater_equal;
        return make(operation, boolean, where, std::move(sides));
    }
    case concatenate: {
        QUARRY_ASSIGN(left, cast(std::move(left), varchar));
        QUARRY_ASSIGN(right, cast(std::move(right), varchar));
        return make(Operation::concatenate, varchar, where, std::move(left), std::move(right));
    }
    default:
        break;
    }
    // A constant text takes the type of the other side.
    if (is_text_constant(left) != is_text_constant(right)) {
        Expression& text = is_text_constant(left) ? left : right;
        const Type other = is_text_constant(left) ? right.type : left.type;
        if (!other.is(TypeId::varchar))
            QUARRY_ASSIGN(text, cast(std::move(text), other));
    }
    if (sum) {
        const bool left_date = left.type.is(TypeId::date);
        const bool right_date = right.type.is(TypeId::date);
        const auto days = [&](Expression date, Expression count) -> Result<Expression> {
            QUARRY_ASSIGN(count, cast(std::move(count), bigint));
            Expression result =
                make(Operation::add_days, Type{TypeId::date}, where, std::move(date), std::move(count));
            result.count = op == subtract ? -1 : 1;
            return result;
        };
        const auto countable = [](const Type& type) { return type.is_whole() || type.is(TypeId::null); };
        if (left_date && countable(right.type))
            return days(std::move(left), std::move(right));
        if (right_date && countable(left.type) && op == add)
            return days(std::move(right), std::move(left));
        if (left_date && right_date && op == subtract) {
            return make(Operation::days_between, bigint, where, std::move(left), std::move(right));
        }
        if (left.type.is(TypeId::timestamp) && right.type.is(TypeId::timestamp)) {
            return fail(ErrorCode::unsupported, "the difference of two timestamps is not supported",
                        "cast both to DATE to get days", where);
        }
    }
    return arithmetic(op, std::move(left), std::move(right), where);
}

Result<Expression> ExpressionBinder::choose(const sql::Case& node, SourceRange where) {
    std::vector<Expression> conditions;
    std::vector<Expression> results;
    if (node.operand) {
        QUARRY_TRY(operand, bind(*node.operand));
        conditions.push_back(std::move(operand));
    }
    for (const auto& branch : node.branches) {
        QUARRY_TRY(condition, bind(*branch.condition));
        if (!node.operand)
            QUARRY_ASSIGN(condition, expect(std::move(condition), TypeId::boolean, "WHEN"));
        conditions.push_back(std::move(condition));
        QUARRY_TRY(result, bind(*branch.result));
        results.push_back(std::move(result));
    }
    if (node.otherwise) {
        QUARRY_TRY(result, bind(*node.otherwise));
        results.push_back(std::move(result));
    } else {
        results.push_back(make_constant(Vector::null(Type{}), where));
    }
    if (node.operand)
        QUARRY_CHECK(unify_to_compare(conditions));
    QUARRY_TRY_CONST(type, unify(results, "cannot be results of the same CASE"));
    // The order is: value to compare, condition, result, condition, result, ..., else.
    std::vector<Expression> arguments;
    std::size_t next = 0;
    if (node.operand)
        arguments.push_back(std::move(conditions[next++]));
    for (std::size_t index = 0; index < node.branches.size(); ++index) {
        arguments.push_back(std::move(conditions[next++]));
        arguments.push_back(std::move(results[index]));
    }
    arguments.push_back(std::move(results.back()));
    return make(node.operand ? Operation::match : Operation::choose, type, where, std::move(arguments));
}

Result<std::vector<Expression>>
ExpressionBinder::bind_all(const std::vector<sql::ExpressionPtr>& expressions) {
    std::vector<Expression> result;
    result.reserve(expressions.size());
    for (const auto& expression : expressions) {
        QUARRY_TRY(bound, bind(*expression));
        result.push_back(std::move(bound));
    }
    return result;
}

Result<Expression> ExpressionBinder::aggregate(AggregateFunction function, const sql::Call& node,
                                               SourceRange where) {
    const std::string& name = node.function.text;
    if (inside_aggregate) {
        return fail(ErrorCode::binding,
                    std::format("{} cannot be inside of another aggregate function", name), {}, where);
    }
    if (aggregates == nullptr) {
        return fail(ErrorCode::binding, std::format("{} cannot be used in {}", name, clause),
                    clause == "WHERE" ? "conditions on groups belong into HAVING" : "", where);
    }
    AggregateCall result{function, std::nullopt, node.distinct, bigint, where, 0, 0};
    if (node.star) {
        result.function = AggregateFunction::count_rows;
    } else {
        ExpressionBinder arguments{
            queries,    scope,   clause,  argument_subqueries == nullptr ? subqueries : *argument_subqueries,
            aggregates, nullptr, aliases, known_subqueries,
            true};
        QUARRY_TRY(argument, arguments.bind(*node.arguments[0]));
        if (argument.type.is(TypeId::null))
            QUARRY_ASSIGN(argument, cast(std::move(argument), integer));
        if (function == AggregateFunction::sum || function == AggregateFunction::average) {
            QUARRY_ASSIGN(argument, expect_number(std::move(argument), name));
            result.type = function == AggregateFunction::average || argument.type.is(TypeId::real)
                              ? real
                              : Type::decimal(max_decimal_width, argument.type.scale);
        } else if (function != AggregateFunction::count) {
            result.type = argument.type;
            result.distinct = false; // changes nothing
        }
        result.hash = argument.hash();
        result.argument = std::move(argument);
    }
    std::size_t index = 0;
    for (; index < aggregates->size(); ++index) {
        const AggregateCall& other = (*aggregates)[index];
        if (other.hash == result.hash && other.function == result.function &&
            other.distinct == result.distinct && other.argument.has_value() == result.argument.has_value() &&
            (!other.argument || other.argument->same(*result.argument))) {
            break;
        }
    }
    const Type type = result.type;
    if (index == aggregates->size()) {
        result.id = queries.ids().take();
        aggregates->push_back(std::move(result));
    }
    return make_column((*aggregates)[index].id, type, where);
}

Result<Expression> ExpressionBinder::call(const sql::Call& node, SourceRange where) {
    const std::string& name = node.function.text;
    const auto known = std::ranges::find(functions, name, &Function::name);
    if (known == functions.end()) {
        std::vector<std::string_view> names;
        std::ranges::transform(functions, std::back_inserter(names), &Function::name);
        const std::string_view close = closest_name(name, names);
        return unknown_name(std::format("there is no function {}", name), close, node.function.where);
    }
    const std::string usage = std::format("write {}", known->usage);
    const auto function = aggregate_function(name);
    if (node.star ? name != "count"
                  : (node.arguments.size() < known->least || node.arguments.size() > known->most)) {
        return fail(ErrorCode::binding, std::format("{} cannot have these arguments", name), usage, where);
    }
    if (function)
        return aggregate(*function, node, where);
    if (node.distinct) {
        return fail(ErrorCode::binding,
                    std::format("DISTINCT is only possible in aggregate functions, not in {}", name), {},
                    where);
    }

    QUARRY_TRY(arguments, bind_all(node.arguments));
    Expression& first = arguments[0];
    if (name == "coalesce") {
        QUARRY_TRY_CONST(type, unify(arguments, "cannot be used in the same COALESCE"));
        return make(Operation::coalesce, type, where, std::move(arguments));
    }
    if (name == "nullif") {
        // The first value keeps its type. It is cast for the comparison only.
        std::vector<Expression> sides = arguments;
        QUARRY_CHECK(unify_to_compare(sides));
        if (is_text_constant(first))
            first = std::move(sides[0]);
        const Type type = first.type;
        return make(Operation::null_if, type, where, std::move(first), std::move(sides[1]));
    }
    if (name == "mod") {
        return arithmetic(sql::BinaryOperator::modulo, std::move(first), std::move(arguments[1]), where);
    }
    if (name == "year" || name == "month" || name == "day") {
        if (!first.type.is(TypeId::timestamp))
            QUARRY_ASSIGN(first, expect(std::move(first), TypeId::date, name));
        Expression result = make(Operation::extract, bigint, where, std::move(first));
        result.field = name == "year"    ? sql::DateField::year
                       : name == "month" ? sql::DateField::month
                                         : sql::DateField::day;
        return result;
    }
    if (name == "length" || name == "lower" || name == "upper" || name == "trim") {
        QUARRY_ASSIGN(first, expect(std::move(first), TypeId::varchar, name));
        if (name == "length")
            return make(Operation::length, bigint, where, std::move(first));
        const Operation operation = name == "lower"   ? Operation::lower
                                    : name == "upper" ? Operation::upper
                                                      : Operation::trim;
        return make(operation, varchar, where, std::move(first));
    }
    if (name == "substring" || name == "substr") {
        QUARRY_ASSIGN(first, expect(std::move(first), TypeId::varchar, name));
        for (std::size_t index = 1; index < arguments.size(); ++index) {
            Expression& argument = arguments[index];
            if (!argument.type.is_whole() && !argument.type.is(TypeId::null)) {
                return fail(ErrorCode::binding,
                            std::format("{} needs whole numbers as begin and length", name), usage,
                            argument.where);
            }
            QUARRY_ASSIGN(argument, cast(std::move(argument), bigint));
        }
        return make(Operation::substring, varchar, where, std::move(arguments));
    }

    QUARRY_ASSIGN(first, expect_number(std::move(first), name));
    const Type type = first.type;
    if (name == "abs")
        return make(Operation::absolute, type, where, std::move(first));
    if (name == "sqrt") {
        QUARRY_ASSIGN(first, cast(std::move(first), real, where));
        return make(Operation::square_root, real, where, std::move(first));
    }
    std::int64_t digits = 0;
    if (arguments.size() == 2) {
        const Expression& second = arguments[1];
        if (second.operation != Operation::constant || !second.type.is(TypeId::integer) ||
            second.value.at<std::int32_t>(0) < 0) {
            return fail(ErrorCode::unsupported, "round needs a constant number of digits, which is 0 or more",
                        usage, second.where);
        }
        digits = second.value.at<std::int32_t>(0);
    }
    if (type.is_whole())
        return first;
    if (type.is(TypeId::decimal)) {
        if (digits >= type.scale)
            return first;
        const Type rounded = Type::decimal(type.width, static_cast<std::uint8_t>(digits));
        if (name == "round")
            return cast(std::move(first), rounded, where);
        return make(name == "floor" ? Operation::floor : Operation::ceiling, rounded, where,
                    std::move(first));
    }
    Expression result = make(name == "round"   ? Operation::round
                             : name == "floor" ? Operation::floor
                                               : Operation::ceiling,
                             real, where, std::move(first));
    result.count = digits;
    return result;
}

} // namespace quarry::bind

#include "engine/bind/expression.hpp"

#include "engine/common/text.hpp"
#include "engine/common/values.hpp"

#include <algorithm>
#include <format>
#include <utility>

namespace quarry::bind {

namespace {

bool same_value(const Vector& a, const Vector& b) {
    if (a.type() != b.type() || a.is_valid(0) != b.is_valid(0))
        return false;
    if (!a.is_valid(0))
        return true;
    return dispatch(a.type().physical(), [&]<class T>() { return equal<T>(a.at<T>(0), b.at<T>(0)); });
}

Result<Expression> read_constant(const Expression& operand, const Type& type, SourceRange where) {
    const auto text = operand.value.at<std::string_view>(0);
    return dispatch(type.physical(), [&]<class T>() -> Result<Expression> {
        const auto value = read_value<T>(text, type);
        if (!value) {
            return fail(ErrorCode::conversion,
                        std::format("'{}' cannot be read as {}: {}", text, type.to_string(), value.error()),
                        {}, operand.where);
        }
        return make_constant(Vector::constant(type, *value), where);
    });
}

Expression make_cast(Expression operand, const Type& type, SourceRange where) {
    Expression result;
    result.operation = Operation::cast;
    result.type = type;
    result.where = where;
    result.arguments.push_back(std::move(operand));
    return result;
}

} // namespace

bool Expression::same(const Expression& other) const {
    return operation == other.operation && type == other.type && index == other.index &&
           count == other.count && field == other.field && arguments.size() == other.arguments.size() &&
           (operation != Operation::constant || same_value(value, other.value)) &&
           std::ranges::equal(arguments, other.arguments,
                              [](const Expression& a, const Expression& b) { return a.same(b); });
}

std::uint64_t Expression::hash_with(std::span<const std::uint64_t> hashes) const {
    std::uint64_t result = mix(static_cast<std::uint64_t>(operation), static_cast<std::uint64_t>(type.id));
    result = mix(result, std::uint64_t{type.width} * 256 + type.scale);
    result = mix(result, index);
    result = mix(result, static_cast<std::uint64_t>(count));
    result = mix(result, static_cast<std::uint64_t>(field));
    if (operation == Operation::constant && value.is_valid(0)) {
        result = mix(result, dispatch(value.type().physical(),
                                      [&]<class T>() { return quarry::hash(value.at<T>(0)); }));
    }
    for (const std::uint64_t argument : hashes)
        result = mix(result, argument);
    return result;
}

std::uint64_t Expression::hash() const {
    std::vector<std::uint64_t> hashes;
    hashes.reserve(arguments.size());
    for (const Expression& argument : arguments)
        hashes.push_back(argument.hash());
    return hash_with(hashes);
}

Expression make_column(std::size_t index, Type type, SourceRange where) {
    Expression result;
    result.operation = Operation::column;
    result.type = type;
    result.where = where;
    result.index = index;
    return result;
}

Expression make_constant(Vector value, SourceRange where) {
    Expression result;
    result.type = value.type();
    result.where = where;
    result.value = std::move(value);
    return result;
}

bool can_cast(const Type& from, const Type& to) {
    if (from == to || from.is(TypeId::null) || from.is(TypeId::varchar) || to.is(TypeId::varchar))
        return true;
    const auto numeric = [](const Type& type) { return type.is_number() || type.is(TypeId::boolean); };
    const auto time = [](const Type& type) { return type.is(TypeId::date) || type.is(TypeId::timestamp); };
    return (numeric(from) && numeric(to)) || (time(from) && time(to));
}

Type as_decimal(const Type& type) {
    if (type.is(TypeId::integer))
        return Type::decimal(10, 0);
    if (type.is(TypeId::bigint))
        return Type::decimal(19, 0);
    return type;
}

std::optional<Type> common_type(const Type& a, const Type& b) {
    if (a == b || b.is(TypeId::null))
        return a;
    if (a.is(TypeId::null))
        return b;
    if (a.is_number() && b.is_number()) {
        if (a.is(TypeId::real) || b.is(TypeId::real))
            return Type{TypeId::real};
        if (a.is_whole() && b.is_whole())
            return Type{TypeId::bigint};
        const Type x = as_decimal(a);
        const Type y = as_decimal(b);
        const int scale = std::max(x.scale, y.scale);
        const int whole = std::max(x.width - x.scale, y.width - y.scale);
        return Type::decimal(static_cast<std::uint8_t>(std::min<int>(whole + scale, max_decimal_width)),
                             static_cast<std::uint8_t>(scale));
    }
    const auto time = [](const Type& type) { return type.is(TypeId::date) || type.is(TypeId::timestamp); };
    if (time(a) && time(b))
        return Type{TypeId::timestamp};
    return std::nullopt;
}

Result<Expression> cast(Expression operand, const Type& type, SourceRange where) {
    if (operand.type == type)
        return operand;
    if (operand.operation == Operation::constant) {
        if (!operand.value.is_valid(0))
            return make_constant(Vector::null(type), where);
        if (operand.type.is(TypeId::varchar))
            return read_constant(operand, type, where);
    }
    if (!can_cast(operand.type, type)) {
        return fail(ErrorCode::binding,
                    std::format("{} cannot be turned into {}", operand.type.to_string(), type.to_string()),
                    {}, where);
    }
    return make_cast(std::move(operand), type, where);
}

Result<Expression> cast(Expression operand, const Type& type) {
    const SourceRange where = operand.where;
    return cast(std::move(operand), type, where);
}

Result<Expression> written_cast(Expression operand, const Type& type, SourceRange where) {
    const bool text = operand.operation == Operation::constant && operand.type.is(TypeId::varchar);
    if (!text || type.is(TypeId::varchar) || !operand.value.is_valid(0))
        return cast(std::move(operand), type, where);
    if (auto value = read_constant(operand, type, where))
        return value;
    return make_cast(std::move(operand), type, where);
}

Expression combine(std::vector<Expression> parts, Operation operation) {
    // Joins neighbours until one is left.
    while (parts.size() > 1) {
        std::vector<Expression> next;
        next.reserve((parts.size() + 1) / 2);
        for (std::size_t index = 0; index + 1 < parts.size(); index += 2) {
            Expression both;
            both.operation = operation;
            both.type = Type{TypeId::boolean};
            both.where = {parts[index].where.begin, parts[index + 1].where.end};
            both.arguments.push_back(std::move(parts[index]));
            both.arguments.push_back(std::move(parts[index + 1]));
            next.push_back(std::move(both));
        }
        if (parts.size() % 2 == 1)
            next.push_back(std::move(parts.back()));
        parts = std::move(next);
    }
    return std::move(parts[0]);
}

std::size_t depth_of(const Expression& expression, std::size_t most) {
    std::size_t deepest = 0;
    for (const Expression& argument : expression.arguments) {
        if (deepest >= most)
            break;
        deepest = std::max(deepest, depth_of(argument, most - 1));
    }
    return deepest + 1;
}

} // namespace quarry::bind

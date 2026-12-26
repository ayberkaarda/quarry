#include "engine/opt/failure.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <type_traits>
#include <vector>

namespace quarry::opt {

namespace {

using bind::Expression;
using bind::Operation;

/// What is known about the values of an expression. `most` is the largest absolute
/// value of the number in memory, so 1.50 has 150.
struct Facts {
    bool fails = false;
    double most = std::numeric_limits<double>::infinity();
};

double power(int exponent) { return std::pow(10.0, exponent); }

/// The largest absolute value that a type can hold. -2,147,483,648 is an INTEGER.
double capacity(const Type& type) {
    switch (type.id) {
    case TypeId::boolean:
        return 1;
    case TypeId::integer:
        return 2'147'483'648.0;
    case TypeId::bigint:
        return 9'223'372'036'854'775'808.0;
    case TypeId::decimal:
        return power(type.width) - 1;
    default:
        return std::numeric_limits<double>::infinity();
    }
}

/// Whether all numbers between -`most` and `most` fit.
bool fits(double most, const Type& type) {
    if (type.is(TypeId::real))
        return true;
    const double largest = type.is(TypeId::decimal) ? capacity(type) : capacity(type) - 1;
    // From here on a DOUBLE has no longer every whole number.
    static constexpr double exact = 9'007'199'254'740'992.0;
    return largest < exact ? most <= largest : most < largest * (1 - 1e-9);
}

bool is_exact(const Type& type) { return type.is_whole() || type.is(TypeId::decimal); }

Facts of_cast(const Type& from, const Type& to, double most) {
    if (from == to || from.is(TypeId::null) || to.is(TypeId::varchar) || to.is(TypeId::boolean))
        return {from.is(TypeId::varchar) && !to.is(TypeId::varchar), capacity(to)};
    if (from.is(TypeId::varchar) || (from.is(TypeId::real) && is_exact(to)))
        return {true, capacity(to)};
    if (is_exact(to)) {
        const bool rounds = to.scale < from.scale; // that can add one
        const double value = most * power(int{to.scale} - int{from.scale}) + (rounds ? 1 : 0);
        const bool wider = from.is(TypeId::decimal) && to.is(TypeId::decimal) && !rounds &&
                           to.width - to.scale >= from.width - from.scale;
        if (wider)
            return {false, std::min(value, capacity(to))};
        return {!fits(value, to), std::min(value, capacity(to))};
    }
    return {false, capacity(to)};
}

double of_constant(const Expression& expression) {
    if (!expression.value.is_valid(0))
        return 0;
    return dispatch(expression.type.physical(), [&]<class T>() {
        const T& value = expression.value.at<T>(0);
        if constexpr (std::is_same_v<T, Int128>) {
            const UInt128 size = value.magnitude();
            return std::ldexp(static_cast<double>(size.high), 64) + static_cast<double>(size.low);
        } else if constexpr (std::is_arithmetic_v<T>) {
            return std::abs(static_cast<double>(value));
        } else {
            return std::numeric_limits<double>::infinity();
        }
    });
}

/// A number that is surely not zero, also after the casts of the binder.
bool is_never_zero(const Expression& expression) {
    if (expression.operation == Operation::cast) {
        const Expression& operand = expression.arguments[0];
        // Digits after the point could be rounded away.
        return (operand.type.is_whole() || expression.type.is(TypeId::real)) && is_never_zero(operand);
    }
    return expression.operation == Operation::constant && expression.value.is_valid(0) &&
           of_constant(expression) > 0;
}

Facts of_operation(const Expression& expression, const std::vector<Facts>& inputs) {
    const Type& type = expression.type;
    const double largest = capacity(type);
    const auto scaled = [&](std::size_t side) {
        return inputs[side].most * power(int{type.scale} - int{expression.arguments[side].type.scale});
    };
    const auto result = [&](double most) {
        if (type.is(TypeId::real))
            return Facts{false, largest};
        return Facts{!fits(most, type), std::min(most, largest)};
    };
    switch (expression.operation) {
    case Operation::constant:
        return {false, of_constant(expression)};
    case Operation::cast:
        if (expression.count != 0)
            return {false, largest};
        return of_cast(expression.arguments[0].type, type, inputs[0].most);
    case Operation::add:
    case Operation::subtract:
        return result(scaled(0) + scaled(1));
    case Operation::multiply:
        return result(inputs[0].most * inputs[1].most);
    case Operation::negate:
    case Operation::absolute:
        return type.is(TypeId::decimal) ? inputs[0] : result(inputs[0].most);
    case Operation::divide:
    case Operation::modulo: {
        const bool scales = !type.is_whole() && !(fits(scaled(0), type) && fits(scaled(1), type));
        return {scales || !is_never_zero(expression.arguments[1]), largest};
    }
    case Operation::add_days:
    case Operation::add_interval:
        return {true, largest};
    default:
        return {false, largest};
    }
}

Facts look(const Expression& expression) {
    std::vector<Facts> inputs;
    inputs.reserve(expression.arguments.size());
    bool fails = false;
    for (const Expression& argument : expression.arguments) {
        inputs.push_back(look(argument));
        fails = fails || inputs.back().fails;
    }
    Facts facts = of_operation(expression, inputs);
    facts.fails = facts.fails || fails;
    return facts;
}

} // namespace

bool can_fail(const Expression& expression) { return look(expression).fails; }

bool sum_can_fail(const bind::AggregateCall& call) {
    // An average is a DOUBLE, and a DOUBLE has infinity.
    if (call.function != bind::AggregateFunction::sum || call.type.is(TypeId::real))
        return false;
    // No table has 2^63 rows.
    return call.argument && look(*call.argument).most * 0x1p63 >= power(call.type.width);
}

} // namespace quarry::opt

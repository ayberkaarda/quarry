#include "engine/exec/zones.hpp"

#include "engine/exec/evaluate.hpp"

#include <optional>
#include <utility>

namespace quarry::exec {

namespace {

using bind::Expression;
using bind::Operation;

/// The column if a larger value of it never makes the expression smaller.
std::optional<std::size_t> rising_column(const Expression& expression) {
    const Expression* at = &expression;
    while (at->operation == Operation::cast) {
        const auto ordered = [](const Type& type) {
            return type.is_number() || type.is(TypeId::date) || type.is(TypeId::timestamp);
        };
        if (!ordered(at->type) || !ordered(at->arguments[0].type))
            return std::nullopt;
        at = at->arguments.data();
    }
    if (at->operation != Operation::column)
        return std::nullopt;
    return at->index;
}

/// The value of a comparison for one row, or nothing if it is null or not known.
std::optional<bool> holds(Operation operation, const Expression& left, const Expression& right,
                          const DataChunk& row) {
    Expression probe;
    probe.operation = operation;
    probe.type = Type{TypeId::boolean};
    probe.arguments = {left, right};
    const auto value = evaluate(probe, row, SelectionVector::all(1));
    if (!value || !value->is_valid(0))
        return std::nullopt;
    return value->at<std::uint8_t>(0) != 0;
}

/// Column and constant, on either side.
Outcomes compare(Operation operation, const Expression& left, const Expression& right, const Zone& zone) {
    const bool swapped = left.operation == Operation::constant;
    const Expression& constant = swapped ? left : right;
    const auto column = rising_column(swapped ? right : left);
    if (constant.operation != Operation::constant || !column)
        return {};
    if (!constant.value.is_valid(0) || !zone.smallest.columns[*column].is_valid(0))
        return {false, false, true};
    const bool unknown = zone.has_null[*column];
    const auto at = [&](Operation other, const DataChunk& row) { return holds(other, left, right, row); };
    switch (operation) {
    case Operation::equal: {
        const Operation not_above = swapped ? Operation::greater_equal : Operation::less_equal;
        const Operation not_below = swapped ? Operation::less_equal : Operation::greater_equal;
        const bool inside =
            at(not_above, zone.smallest).value_or(true) && at(not_below, zone.largest).value_or(true);
        const bool always = at(Operation::equal, zone.smallest).value_or(false) &&
                            at(Operation::equal, zone.largest).value_or(false);
        return {inside, !always, unknown};
    }
    case Operation::not_equal: {
        const Outcomes equal = compare(Operation::equal, left, right, zone);
        return {equal.no, equal.yes, unknown};
    }
    default: {
        const bool wants_large = operation == Operation::greater || operation == Operation::greater_equal;
        const DataChunk& best = wants_large != swapped ? zone.largest : zone.smallest;
        const DataChunk& worst = wants_large != swapped ? zone.smallest : zone.largest;
        return {at(operation, best).value_or(true), !at(operation, worst).value_or(false), unknown};
    }
    }
}

Outcomes both(const Outcomes& a, const Outcomes& b) {
    return {a.yes && b.yes, a.no || b.no,
            (a.unknown && (b.unknown || b.yes)) || (b.unknown && (a.unknown || a.yes))};
}
Outcomes opposite(const Outcomes& a) { return {a.no, a.yes, a.unknown}; }
Outcomes either(const Outcomes& a, const Outcomes& b) { return opposite(both(opposite(a), opposite(b))); }

} // namespace

// NOLINTNEXTLINE(misc-no-recursion)
Outcomes outcomes(const Expression& condition, const Zone& zone) {
    const auto& arguments = condition.arguments;
    switch (condition.operation) {
    case Operation::constant: {
        const bool valid = condition.value.is_valid(0);
        const bool yes = valid && condition.value.at<std::uint8_t>(0) != 0;
        return {yes, valid && !yes, !valid};
    }
    case Operation::column: {
        const Vector& largest = zone.largest.columns[condition.index];
        if (!largest.is_valid(0))
            return {false, false, true};
        return {largest.at<std::uint8_t>(0) != 0,
                zone.smallest.columns[condition.index].at<std::uint8_t>(0) == 0,
                zone.has_null[condition.index]};
    }
    case Operation::equal:
    case Operation::not_equal:
    case Operation::less:
    case Operation::less_equal:
    case Operation::greater:
    case Operation::greater_equal:
        return compare(condition.operation, arguments[0], arguments[1], zone);
    case Operation::between:
        return both(compare(Operation::greater_equal, arguments[0], arguments[1], zone),
                    compare(Operation::less_equal, arguments[0], arguments[2], zone));
    case Operation::in_list: {
        // Looking at a long list would take longer than it can save.
        static constexpr std::size_t longest = 64;
        if (arguments.size() > longest)
            return {};
        Outcomes result{false, true, false};
        for (std::size_t index = 1; index < arguments.size(); ++index)
            result = either(result, compare(Operation::equal, arguments[0], arguments[index], zone));
        return result;
    }
    case Operation::is_null:
        if (const auto column = rising_column(arguments[0]))
            return {zone.has_null[*column], zone.smallest.columns[*column].is_valid(0), false};
        return {};
    case Operation::logical_not:
        return opposite(outcomes(arguments[0], zone));
    case Operation::logical_and:
        return both(outcomes(arguments[0], zone), outcomes(arguments[1], zone));
    case Operation::logical_or:
        return either(outcomes(arguments[0], zone), outcomes(arguments[1], zone));
    default:
        return {};
    }
}

} // namespace quarry::exec

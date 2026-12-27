#include "engine/exec/evaluate.hpp"

#include "engine/common/arithmetic.hpp"
#include "engine/common/calendar.hpp"
#include "engine/common/text.hpp"
#include "engine/common/utf8.hpp"
#include "engine/common/values.hpp"
#include "engine/exec/cast.hpp"
#include "engine/exec/kernels.hpp"
#include "engine/exec/text_functions.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <type_traits>
#include <vector>

namespace quarry::exec {

namespace {

using bind::Expression;
using bind::Operation;

constexpr Type boolean{TypeId::boolean};

template <class T>
inline constexpr bool is_word = std::is_same_v<T, std::int32_t> || std::is_same_v<T, std::int64_t>;
template <class T>
inline constexpr bool is_exact = is_word<T> || std::is_same_v<T, Int128>;

/// Rounds to more than 22 digits by the exact digits of a value below 2^53 / 10^digits. The text of a double
/// is exact, and the way back finds the nearest one.
double round_text(double value, std::size_t digits) {
    // Half way between two results 5^digits divides the value, and only this one is so small. The text would
    // become the even one of the two, but the nearest double to the other one is the value itself.
    if (digits == 23 && std::abs(value) == 0x1p-24)
        return value;
    std::array<char, 330> text{}; // no more than 308 digits, or the power of ten would be infinite
    const auto written = std::to_chars(text.data(), text.data() + text.size(), value, std::chars_format::fixed,
                                       static_cast<int>(digits));
    double rounded = value;
    if (written.ec == std::errc())
        std::from_chars(text.data(), written.ptr, rounded);
    return rounded;
}

std::string_view symbol(Operation operation) {
    switch (operation) {
    case Operation::add:
        return "+";
    case Operation::subtract:
        return "-";
    case Operation::multiply:
        return "*";
    case Operation::divide:
        return "/";
    default:
        return "%";
    }
}

/// Two sides of a comparison after their decimals have got the same type.
struct Aligned {
    Vector left;
    Vector right;
};
Result<Aligned> same_type(const Vector& left, const Vector& right, const DataChunk& chunk,
                          const SelectionVector& selection) {
    if (left.type() == right.type())
        return Aligned{left, right};
    const Type type = bind::common_type(left.type(), right.type()).value_or(left.type());
    QUARRY_TRY(a, cast_to_compare(left, type, chunk, selection));
    QUARRY_TRY(b, cast_to_compare(right, type, chunk, selection));
    return Aligned{std::move(a), std::move(b)};
}

/// One node of an expression with its arguments already computed.
class Node {
  public:
    Node(const Expression& expression, const std::vector<Vector>& inputs, const DataChunk& chunk,
         const SelectionVector& selection)
        : expression_(expression), inputs_(inputs), chunk_(chunk), selection_(selection) {}

    Result<Vector> run() {
        switch (expression_.operation) {
        case Operation::cast:
            if (expression_.count != 0)
                return cast_to_compare(first(), type(), chunk_, selection_);
            return cast_vector(first(), type(), chunk_, selection_, expression_.where);
        case Operation::add:
        case Operation::subtract:
        case Operation::multiply:
        case Operation::divide:
        case Operation::modulo:
            return arithmetic();
        case Operation::negate:
        case Operation::absolute:
            return change_sign();
        case Operation::round:
        case Operation::floor:
        case Operation::ceiling:
        case Operation::square_root:
            return round();
        case Operation::equal:
            return compare([](std::weak_ordering order) { return order == 0; });
        case Operation::not_equal:
            return compare([](std::weak_ordering order) { return order != 0; });
        case Operation::less:
            return compare([](std::weak_ordering order) { return order < 0; });
        case Operation::less_equal:
            return compare([](std::weak_ordering order) { return order <= 0; });
        case Operation::greater:
            return compare([](std::weak_ordering order) { return order > 0; });
        case Operation::greater_equal:
            return compare([](std::weak_ordering order) { return order >= 0; });
        case Operation::logical_not:
            return map<std::uint8_t, std::uint8_t>(
                boolean, chunk_, selection_, [](std::uint8_t value) { return truth(value == 0); }, first());
        case Operation::is_null:
            return is_null();
        case Operation::between:
            return has_one_type() ? between() : compare_each();
        case Operation::in_list:
            return has_one_type() ? in_list() : compare_each();
        case Operation::like:
            return like_pattern();
        case Operation::null_if:
            return null_if();
        case Operation::concatenate:
            return concatenate();
        case Operation::length:
            return map<std::int64_t, std::string_view>(
                type(), chunk_, selection_,
                [](std::string_view text) { return static_cast<std::int64_t>(utf8::length(text)); }, first());
        case Operation::lower:
        case Operation::upper:
            return change_letters();
        case Operation::trim: {
            Vector result =
                map<std::string_view, std::string_view>(type(), chunk_, selection_, trim_spaces, first());
            result.keep_texts_of(first());
            return result;
        }
        case Operation::substring:
            return cut();
        case Operation::extract:
            return extract();
        case Operation::add_days:
            return add_days();
        case Operation::days_between:
            return map<std::int64_t, std::int32_t, std::int32_t>(
                type(), chunk_, selection_,
                [](std::int32_t a, std::int32_t b) { return std::int64_t{a} - b; }, first(), second());
        case Operation::add_interval:
            return add_interval();
        default:
            break;
        }
        return fail(ErrorCode::unsupported, "this expression cannot be computed", {}, expression_.where);
    }

  private:
    [[nodiscard]] const Vector& first() const { return inputs_[0]; }
    [[nodiscard]] const Vector& second() const { return inputs_[1]; }
    [[nodiscard]] const Type& type() const { return expression_.type; }

    /// "3 * 2147483647 does not fit in INTEGER"
    [[nodiscard]] std::unexpected<Error> overflow(std::size_t row) const {
        const std::string left = to_text(first(), row);
        const std::string text =
            expression_.operation == Operation::absolute ? "abs(" + left + ")"
            : inputs_.size() == 1
                ? "-(" + left + ")"
                : std::format("{} {} {}", left, symbol(expression_.operation), to_text(second(), row));
        return fail(ErrorCode::overflow, std::format("{} does not fit in {}", text, type().to_string()),
                    type().is(TypeId::integer)  ? "cast one side to BIGINT"
                    : type().is(TypeId::bigint) ? "cast one side to DECIMAL(38,0) or DOUBLE"
                                                : "cast one side to a DECIMAL with more digits, or to DOUBLE",
                    expression_.where);
    }
    [[nodiscard]] std::unexpected<Error> no_date(std::size_t row) const {
        return fail(ErrorCode::overflow,
                    std::format("the result of {} {} is not between the years 1 and 9999",
                                to_text(first(), row),
                                expression_.operation == Operation::add_days
                                    ? (expression_.count < 0 ? "- " : "+ ") + to_text(second(), row)
                                    : std::format("{:+} {}", expression_.count, sql_name())),
                    {}, expression_.where);
    }
    [[nodiscard]] std::string_view sql_name() const {
        switch (expression_.field) {
        case sql::DateField::year:
            return "YEAR";
        case sql::DateField::month:
            return "MONTH";
        case sql::DateField::day:
            return "DAY";
        case sql::DateField::hour:
            return "HOUR";
        case sql::DateField::minute:
            return "MINUTE";
        case sql::DateField::second:
            break;
        }
        return "SECOND";
    }

    template <class T, class Function>
    Result<Vector> exact(Function function) {
        // A decimal has to stay within its digits, which is less than its memory can hold.
        const bool bounded = type().is(TypeId::decimal);
        const Int128 bound = bounded ? power_of_ten(type().width) : Int128();
        std::optional<std::size_t> failed;
        Vector result;
        if (!bounded) {
            result = checked_map<T, T, T>(type(), chunk_, selection_, failed, function, first(), second());
        } else if constexpr (!std::is_same_v<T, std::int32_t>) {
            T high{};
            if constexpr (std::is_same_v<T, Int128>) {
                high = bound;
            } else {
                high = static_cast<std::int64_t>(bound.low());
            }
            result = checked_map<T, T, T>(
                type(), chunk_, selection_, failed,
                [function, high](const T& a, const T& b, T& value) {
                    const bool wrong = function(a, b, value);
                    if constexpr (std::is_same_v<T, Int128>) {
                        const UInt128 size = value.magnitude();
                        return wrong || size >= high.magnitude();
                    } else {
                        return wrong || value >= high || value <= -high;
                    }
                },
                first(), second());
        }
        if (failed)
            return overflow(*failed);
        return result;
    }

    /// Like `function`, but for sides that have fewer digits after the point than the result.
    template <class T, class Function>
    [[nodiscard]] auto align(Function function) const {
        const auto factor = [&](const Vector& side) {
            const Int128 power = power_of_ten(static_cast<std::size_t>(type().scale - side.type().scale));
            if constexpr (std::is_same_v<T, Int128>) {
                return power;
            } else {
                return static_cast<T>(static_cast<std::int64_t>(power.low()));
            }
        };
        return
            [function, left = factor(first()), right = factor(second())](const T& a, const T& b, T& value) {
                T x{};
                T y{};
                const bool wrong_left = arithmetic::multiply(a, left, x);
                const bool wrong_right = arithmetic::multiply(b, right, y);
                return function(x, y, value) || wrong_left || wrong_right;
            };
    }
    [[nodiscard]] bool is_aligned() const {
        return first().type().scale == type().scale && second().type().scale == type().scale;
    }

    template <class T, class Function>
    Result<Vector> sum(Function function) {
        return is_aligned() ? exact<T>(function) : exact<T>(align<T>(function));
    }

    Result<Vector> arithmetic() {
        return dispatch(type().physical(), [&]<class T>() -> Result<Vector> {
            if constexpr (is_exact<T>) {
                switch (expression_.operation) {
                case Operation::add:
                    return sum<T>(
                        [](const T& a, const T& b, T& value) { return arithmetic::add(a, b, value); });
                case Operation::subtract:
                    return sum<T>(
                        [](const T& a, const T& b, T& value) { return arithmetic::subtract(a, b, value); });
                case Operation::multiply:
                    return exact<T>(
                        [](const T& a, const T& b, T& value) { return arithmetic::multiply(a, b, value); });
                default:
                    return remainder<T>();
                }
            } else if constexpr (std::is_same_v<T, double>) {
                const auto compute = [&](auto function) -> Result<Vector> {
                    return map<double, double, double>(type(), chunk_, selection_, function, first(),
                                                       second());
                };
                switch (expression_.operation) {
                case Operation::add:
                    return compute([](double a, double b) { return a + b; });
                case Operation::subtract:
                    return compute([](double a, double b) { return a - b; });
                case Operation::multiply:
                    return compute([](double a, double b) { return a * b; });
                case Operation::divide:
                    return divide<double>([](const double& a, const double& b, double& value) {
                        value = a / b;
                        return false;
                    });
                default:
                    return divide<double>([](const double& a, const double& b, double& value) {
                        value = std::fmod(a, b);
                        return false;
                    });
                }
            } else {
                return fail(ErrorCode::unsupported, "this type has no arithmetic", {}, expression_.where);
            }
        });
    }

    template <class T, class Function>
    Result<Vector> divide(Function function) {
        std::optional<std::size_t> failed;
        Vector result = checked_map<T, T, T>(
            type(), chunk_, selection_, failed,
            [function](const T& a, const T& b, T& value) { return b == T{} || function(a, b, value); },
            first(), second());
        if (failed && second().at<T>(*failed) != T{})
            return overflow(*failed);
        if (failed) {
            return fail(ErrorCode::division,
                        std::format("division by zero: {} {} 0", to_text(first(), *failed),
                                    symbol(expression_.operation)),
                        "nullif(value, 0) turns a zero into NULL", expression_.where);
        }
        return result;
    }

    template <class T>
    Result<Vector> remainder() {
        const auto compute = [](const T& a, const T& b, T& value) {
            if constexpr (std::is_same_v<T, Int128>) {
                const auto division = checked_divide(a, b);
                value = division ? division->remainder : Int128();
                return value.magnitude() >= power_of_ten(max_decimal_width).magnitude();
            } else {
                // The smallest number divided by -1 does not fit, but the remainder is 0.
                value = b == -1 || b == 0 ? T{0} : static_cast<T>(a % b);
                return false;
            }
        };
        return is_aligned() ? divide<T>(compute) : divide<T>(align<T>(compute));
    }

    Result<Vector> change_sign() {
        const bool absolute = expression_.operation == Operation::absolute;
        return dispatch(type().physical(), [&]<class T>() -> Result<Vector> {
            if constexpr (std::is_same_v<T, double>) {
                return map<double, double>(
                    type(), chunk_, selection_,
                    [absolute](double value) { return absolute ? std::abs(value) : -value; }, first());
            } else if constexpr (is_exact<T>) {
                std::optional<std::size_t> failed;
                Vector result = checked_map<T, T>(
                    type(), chunk_, selection_, failed,
                    [absolute](const T& value, T& changed) {
                        if (absolute && value >= T{}) {
                            changed = value;
                            return false;
                        }
                        return arithmetic::subtract(T{}, value, changed);
                    },
                    first());
                if (failed)
                    return overflow(*failed);
                return result;
            } else {
                return fail(ErrorCode::unsupported, "this type has no sign", {}, expression_.where);
            }
        });
    }

    Result<Vector> round() {
        const Operation operation = expression_.operation;
        if (type().is(TypeId::real)) {
            const std::size_t digits = expression_.count;
            const double factor = std::pow(10.0, static_cast<double>(digits));
            return map<double, double>(
                type(), chunk_, selection_,
                [operation, digits, factor](double value) {
                    if (operation == Operation::floor)
                        return std::floor(value);
                    if (operation == Operation::ceiling)
                        return std::ceil(value);
                    if (operation == Operation::square_root)
                        return std::sqrt(value);
                    const double product = value * factor;
                    // Above this the neighbours of the value are farther away than the last digit.
                    static constexpr double all_whole = 0x1p53;
                    if (!(std::abs(product) < all_whole))
                        return value;
                    // Larger powers of ten are not exact, so a product near a half can be on the wrong side.
                    static constexpr std::size_t exact_powers = 22;
                    if (digits > exact_powers)
                        return round_text(value, digits);
                    const double rest = std::fma(value, factor, -product);
                    // From here on a double has no half. What is missing is in the rest.
                    if (std::abs(product) >= all_whole / 2)
                        return (std::abs(rest) == 0.5 && rest * value > 0 ? product + 2 * rest : product) /
                               factor;
                    double rounded = std::round(product);
                    // 2.675 is a little less than it seems, and its product with 100 is exactly 267.5.
                    if (std::abs(product - std::trunc(product)) == 0.5 &&
                        rest * value < 0)
                        rounded = std::trunc(product);
                    return rounded / factor;
                },
                first());
        }
        // A decimal: the digits after the point go away.
        const Int128 factor = power_of_ten(first().type().scale);
        return dispatch(type().physical(), [&]<class T>() -> Result<Vector> {
            if constexpr (is_exact<T>) {
                return map<T, T>(
                    type(), chunk_, selection_,
                    [&](const T& value) {
                        const auto division =
                            checked_divide(Int128(value), factor).value_or(DivisionResult{});
                        Int128 whole = division.quotient;
                        if (operation == Operation::floor && division.remainder < 0) {
                            whole = checked_subtract(whole, 1).value_or(whole);
                        }
                        if (operation == Operation::ceiling && division.remainder > 0) {
                            whole = checked_add(whole, 1).value_or(whole);
                        }
                        if constexpr (std::is_same_v<T, Int128>) {
                            return whole;
                        } else {
                            return static_cast<T>(static_cast<std::int64_t>(whole.low()));
                        }
                    },
                    first());
            } else {
                return fail(ErrorCode::unsupported, "this type cannot be rounded", {}, expression_.where);
            }
        });
    }

    template <class Function>
    Result<Vector> compare(Function function) const {
        return compare(first(), second(), function);
    }
    template <class Function>
    Result<Vector> compare(const Vector& left, const Vector& right, Function function) const {
        QUARRY_TRY_CONST(sides, same_type(left, right, chunk_, selection_));
        return dispatch(sides.left.type().physical(), [&]<class T>() -> Result<Vector> {
            return map<std::uint8_t, T, T>(
                boolean, chunk_, selection_,
                [function](const T& a, const T& b) { return truth(function(order<T>(a, b))); }, sides.left,
                sides.right);
        });
    }

    [[nodiscard]] bool has_one_type() const {
        return std::ranges::all_of(inputs_,
                                   [&](const Vector& input) { return input.type() == first().type(); });
    }

    /// `between` and `in_list` for sides with different types, one comparison after the other.
    Result<Vector> compare_each() const {
        const bool range = expression_.operation == Operation::between;
        const std::uint8_t decisive = range ? 0 : 1; // the answer that one comparison alone can give
        Vector result = Vector::create(boolean, chunk_.size);
        auto* const values = result.mutable_values<std::uint8_t>();
        std::uint8_t* const validity = result.mutable_validity();
        selection_.for_each([&](std::size_t row) { values[row] = decisive == 1 ? 0 : 1; });
        for (std::size_t index = 1; index < inputs_.size(); ++index) {
            QUARRY_TRY_CONST(answer, compare(first(), inputs_[index], [&](std::weak_ordering order) {
                                 return range ? (index == 1 ? order >= 0 : order <= 0) : order == 0;
                             }));
            selection_.for_each([&](std::size_t row) {
                if (validity[row] != 0 && values[row] == decisive)
                    return;
                if (!answer.is_valid(row)) {
                    validity[row] = 0;
                } else if (answer.at<std::uint8_t>(row) == decisive) {
                    values[row] = decisive;
                    validity[row] = 1;
                }
            });
        }
        return result;
    }

    Vector is_null() {
        Vector result = Vector::create(boolean, chunk_.size);
        if (!first().has_validity())
            return result;
        auto* const values = result.mutable_values<std::uint8_t>();
        selection_.for_each([&](std::size_t row) { values[row] = first().is_valid(row) ? 0 : 1; });
        return result;
    }

    /// value >= low AND value <= high, where one false is enough.
    Vector between() {
        Vector result = Vector::create(boolean, chunk_.size);
        auto* const values = result.mutable_values<std::uint8_t>();
        const Vector& low = inputs_[1];
        const Vector& high = inputs_[2];
        const bool any_null = first().has_validity() || low.has_validity() || high.has_validity();
        std::uint8_t* const validity = any_null ? result.mutable_validity() : nullptr;
        dispatch(first().type().physical(), [&]<class T>() {
            const Reader<T> value(first());
            const Reader<T> from(low);
            const Reader<T> to(high);
            selection_.for_each([&](std::size_t row) {
                if (!any_null) {
                    values[row] =
                        truth(order<T>(value[row], from[row]) >= 0 && order<T>(value[row], to[row]) <= 0);
                    return;
                }
                if (!first().is_valid(row)) {
                    validity[row] = 0;
                    return;
                }
                const bool too_low = low.is_valid(row) && order<T>(value[row], from[row]) < 0;
                const bool too_high = high.is_valid(row) && order<T>(value[row], to[row]) > 0;
                const bool known = too_low || too_high || (low.is_valid(row) && high.is_valid(row));
                values[row] = known && !too_low && !too_high ? 1 : 0;
                validity[row] = known ? 1 : 0;
            });
        });
        return result;
    }

    /// True if one item is equal, otherwise null if the value or an item is null.
    Vector in_list() {
        Vector result = Vector::create(boolean, chunk_.size);
        auto* const values = result.mutable_values<std::uint8_t>();
        const bool any_null = std::ranges::any_of(inputs_, &Vector::has_validity);
        std::uint8_t* const validity = any_null ? result.mutable_validity() : nullptr;
        dispatch(first().type().physical(), [&]<class T>() {
            selection_.for_each([&](std::size_t row) {
                if (!first().is_valid(row)) {
                    validity[row] = 0;
                    return;
                }
                const T& value = first().at<T>(row);
                bool null = false;
                for (std::size_t item = 1; item < inputs_.size(); ++item) {
                    if (!inputs_[item].is_valid(row)) {
                        null = true;
                    } else if (equal<T>(value, inputs_[item].at<T>(row))) {
                        values[row] = 1;
                        return;
                    }
                }
                if (null)
                    validity[row] = 0;
            });
        });
        return result;
    }

    Vector like_pattern() {
        return map<std::uint8_t, std::string_view, std::string_view>(
            boolean, chunk_, selection_,
            [](std::string_view text, std::string_view pattern) { return truth(like(text, pattern)); },
            first(), second());
    }

    Result<Vector> null_if() {
        QUARRY_TRY(left, cast_to_compare(first(), second().type(), chunk_, selection_));
        Vector result = Vector::create(type(), chunk_.size);
        std::uint8_t* const validity = result.mutable_validity();
        dispatch(left.type().physical(), [&]<class T>() {
            selection_.for_each([&](std::size_t row) {
                const bool same = left.is_valid(row) && second().is_valid(row) &&
                                  equal<T>(left.at<T>(row), second().at<T>(row));
                validity[row] = first().is_valid(row) && !same ? 1 : 0;
            });
        });
        dispatch(type().physical(), [&]<class T>() {
            T* const values = result.mutable_values<T>();
            selection_.for_each([&](std::size_t row) { values[row] = first().at<T>(row); });
        });
        result.keep_texts_of(first());
        return result;
    }

    Vector concatenate() {
        auto arena = std::make_shared<TextArena>();
        Vector result = map<std::string_view, std::string_view, std::string_view>(
            type(), chunk_, selection_,
            [&](std::string_view a, std::string_view b) {
                if (a.empty() && b.empty())
                    return std::string_view();
                char* const place = arena->allocate(a.size() + b.size());
                std::ranges::copy(b, std::ranges::copy(a, place).out);
                return std::string_view(place, a.size() + b.size());
            },
            first(), second());
        result.keep(std::move(arena));
        return result;
    }

    Vector change_letters() {
        auto arena = std::make_shared<TextArena>();
        const bool upper = expression_.operation == Operation::upper;
        Vector result = map<std::string_view, std::string_view>(
            type(), chunk_, selection_,
            [&](std::string_view text) { return change_case(text, upper, *arena); }, first());
        result.keep(std::move(arena));
        return result;
    }

    Vector cut() {
        Vector result;
        if (inputs_.size() == 2) {
            result = map<std::string_view, std::string_view, std::int64_t>(
                type(), chunk_, selection_,
                [](std::string_view text, std::int64_t begin) { return substring(text, begin, INT64_MAX); },
                first(), second());
        } else {
            result = map<std::string_view, std::string_view, std::int64_t, std::int64_t>(
                type(), chunk_, selection_, substring, first(), second(), inputs_[2]);
        }
        result.keep_texts_of(first());
        return result;
    }

    Vector extract() {
        const sql::DateField field = expression_.field;
        const auto of_day = [field](std::int32_t day) -> std::int64_t {
            const calendar::Date date = calendar::date_from(day);
            if (field == sql::DateField::year)
                return date.year;
            return field == sql::DateField::month ? date.month : date.day;
        };
        const bool time = field == sql::DateField::hour || field == sql::DateField::minute ||
                          field == sql::DateField::second;
        if (first().type().is(TypeId::date)) {
            return map<std::int64_t, std::int32_t>(
                type(), chunk_, selection_, [&](std::int32_t day) { return time ? 0 : of_day(day); },
                first());
        }
        return map<std::int64_t, std::int64_t>(
            type(), chunk_, selection_,
            [&](std::int64_t value) -> std::int64_t {
                if (!time)
                    return of_day(calendar::day_of(value));
                const std::int64_t seconds = calendar::time_of(value) / calendar::microseconds_per_second;
                if (field == sql::DateField::hour)
                    return seconds / 3'600;
                return field == sql::DateField::minute ? seconds / 60 % 60 : seconds % 60;
            },
            first());
    }

    Result<Vector> add_days() {
        const bool minus = expression_.count < 0;
        std::optional<std::size_t> failed;
        Vector result = checked_map<std::int32_t, std::int32_t, std::int64_t>(
            type(), chunk_, selection_, failed,
            [minus](std::int32_t day, std::int64_t count, std::int32_t& value) {
                std::int64_t sum = 0;
                if (minus ? arithmetic::subtract(std::int64_t{day}, count, sum)
                          : arithmetic::add(std::int64_t{day}, count, sum)) {
                    return true;
                }
                const auto checked = calendar::checked_day(sum);
                value = checked.value_or(0);
                return !checked.has_value();
            },
            first(), second());
        if (failed)
            return no_date(*failed);
        return result;
    }

    Result<Vector> add_interval() {
        const std::int64_t count = expression_.count;
        const sql::DateField field = expression_.field;
        const bool months = field == sql::DateField::year || field == sql::DateField::month;
        const std::int64_t unit = field == sql::DateField::year    ? 12
                                  : field == sql::DateField::month ? 1
                                  : field == sql::DateField::day   ? calendar::microseconds_per_day
                                  : field == sql::DateField::hour  ? 3'600 * calendar::microseconds_per_second
                                  : field == sql::DateField::minute ? 60 * calendar::microseconds_per_second
                                                                    : calendar::microseconds_per_second;
        std::int64_t distance = 0;
        const bool too_long = arithmetic::multiply(count, unit, distance);
        std::optional<std::size_t> failed;
        Vector result = checked_map<std::int64_t, std::int64_t>(
            type(), chunk_, selection_, failed,
            [=](std::int64_t value, std::int64_t& moved) {
                if (too_long)
                    return true;
                if (months) {
                    const auto sum = calendar::add_months(value, distance);
                    moved = sum.value_or(0);
                    return !sum.has_value();
                }
                if (arithmetic::add(value, distance, moved))
                    return true;
                return moved < calendar::first_day * calendar::microseconds_per_day ||
                       moved >= (calendar::last_day + std::int64_t{1}) * calendar::microseconds_per_day;
            },
            first());
        if (failed)
            return no_date(*failed);
        return result;
    }

    const Expression& expression_;
    const std::vector<Vector>& inputs_;
    const DataChunk& chunk_;
    const SelectionVector& selection_;
};

/// AND and OR: `decisive` is the value that one side alone can give.
Result<Vector> connect(const Expression& expression, const DataChunk& chunk,
                       const SelectionVector& selection) {
    const std::uint8_t decisive = expression.operation == Operation::logical_or ? 1 : 0;
    QUARRY_TRY(left, evaluate(expression.arguments[0], chunk, selection));
    const auto decided = [&](const Vector& side, std::size_t row) {
        return side.is_valid(row) && side.at<std::uint8_t>(row) == decisive;
    };
    const SelectionVector rest = selection.where([&](std::size_t row) { return !decided(left, row); });
    Vector right = left;
    if (!rest.empty())
        QUARRY_ASSIGN(right, evaluate(expression.arguments[1], chunk, rest));
    Vector result = Vector::create(boolean, chunk.size);
    auto* const values = result.mutable_values<std::uint8_t>();
    if (decisive == 1)
        selection.for_each([&](std::size_t row) { values[row] = 1; });
    const bool any_null = left.has_validity() || right.has_validity();
    std::uint8_t* const validity = any_null ? result.mutable_validity() : nullptr;
    rest.for_each([&](std::size_t row) {
        if (decided(right, row)) {
            values[row] = decisive;
        } else {
            values[row] = decisive == 1 ? 0 : 1;
            if (any_null && (!left.is_valid(row) || !right.is_valid(row)))
                validity[row] = 0;
        }
    });
    return result;
}

/// Collects a result from parts that belong to different rows.
class Merge {
  public:
    Merge(const Type& type, std::size_t size) : result_(Vector::create(type, size)) {}

    void add(const Vector& part, const SelectionVector& rows) {
        dispatch(result_.type().physical(), [&]<class T>() {
            T* const values = result_.mutable_values<T>();
            rows.for_each([&](std::size_t row) { values[row] = part.at<T>(row); });
        });
        // A later part can give a value to a row that was null before.
        if (part.has_validity() || result_.has_validity()) {
            std::uint8_t* const validity = result_.mutable_validity();
            rows.for_each([&](std::size_t row) { validity[row] = part.is_valid(row) ? 1 : 0; });
        }
        result_.keep_texts_of(part);
    }
    Vector take() { return std::move(result_); }

  private:
    Vector result_;
};

Result<Vector> choose(const Expression& expression, const DataChunk& chunk,
                      const SelectionVector& selection) {
    Merge result(expression.type, chunk.size);
    SelectionVector rest = selection;
    std::size_t next = 0;
    std::optional<Vector> operand;
    if (expression.operation == Operation::match) {
        QUARRY_ASSIGN(operand, evaluate(expression.arguments[next++], chunk, selection));
    }
    for (; next + 1 < expression.arguments.size() && !rest.empty(); next += 2) {
        SelectionVector chosen = rest;
        if (operand) {
            QUARRY_TRY_CONST(value, evaluate(expression.arguments[next], chunk, rest));
            QUARRY_TRY_CONST(sides, same_type(*operand, value, chunk, rest));
            chosen = rest.where([&](std::size_t row) {
                return sides.left.is_valid(row) && sides.right.is_valid(row) &&
                       dispatch(sides.left.type().physical(), [&]<class T>() {
                           return equal<T>(sides.left.at<T>(row), sides.right.at<T>(row));
                       });
            });
        } else {
            QUARRY_ASSIGN(chosen, select_rows(expression.arguments[next], chunk, rest));
        }
        if (chosen.empty())
            continue;
        QUARRY_TRY_CONST(value, evaluate(expression.arguments[next + 1], chunk, chosen));
        result.add(value, chosen);
        std::vector<std::uint8_t> done(chunk.size);
        chosen.for_each([&](std::size_t row) { done[row] = 1; });
        rest = rest.where([&](std::size_t row) { return done[row] == 0; });
    }
    if (!rest.empty()) {
        QUARRY_TRY_CONST(value, evaluate(expression.arguments.back(), chunk, rest));
        result.add(value, rest);
    }
    return result.take();
}

Result<Vector> coalesce(const Expression& expression, const DataChunk& chunk,
                        const SelectionVector& selection) {
    Merge result(expression.type, chunk.size);
    SelectionVector rest = selection;
    for (const Expression& argument : expression.arguments) {
        if (rest.empty())
            break;
        QUARRY_TRY(value, evaluate(argument, chunk, rest));
        result.add(value, rest);
        rest = rest.where([&](std::size_t row) { return !value.is_valid(row); });
    }
    return result.take();
}

Result<Vector> evaluate_node(const Expression& expression, const DataChunk& chunk,
                             const SelectionVector& selection) {
    switch (expression.operation) {
    case Operation::logical_and:
    case Operation::logical_or:
        return connect(expression, chunk, selection);
    case Operation::choose:
    case Operation::match:
        return choose(expression, chunk, selection);
    case Operation::coalesce:
        return coalesce(expression, chunk, selection);
    default:
        break;
    }
    std::vector<Vector> inputs;
    inputs.reserve(expression.arguments.size());
    bool constant = true;
    for (const Expression& argument : expression.arguments) {
        QUARRY_TRY(input, evaluate(argument, chunk, selection));
        constant = constant && input.is_constant();
        inputs.push_back(std::move(input));
    }
    if (!constant)
        return Node(expression, inputs, chunk, selection).run();
    // One row is enough. The result stands for all.
    DataChunk one;
    one.size = 1;
    QUARRY_TRY(result, Node(expression, inputs, one, SelectionVector::all(1)).run());
    result.set_constant();
    return result;
}

} // namespace

Result<Vector> evaluate(const Expression& expression, const DataChunk& chunk,
                        const SelectionVector& selection) {
    if (expression.operation == Operation::constant)
        return expression.value;
    if (selection.empty())
        return Vector::null(expression.type);
    if (expression.operation == Operation::column)
        return chunk.columns[expression.index];
    return evaluate_node(expression, chunk, selection);
}

Result<SelectionVector> select_rows(const Expression& condition, const DataChunk& chunk,
                                    const SelectionVector& selection) {
    if (condition.operation == Operation::logical_and) {
        QUARRY_TRY_CONST(left, select_rows(condition.arguments[0], chunk, selection));
        return select_rows(condition.arguments[1], chunk, left);
    }
    QUARRY_TRY(value, evaluate(condition, chunk, selection));
    const Reader<std::uint8_t> values(value);
    if (!value.has_validity())
        return selection.where([&](std::size_t row) { return values[row] != 0; });
    return selection.where([&](std::size_t row) { return value.is_valid(row) && values[row] != 0; });
}

} // namespace quarry::exec

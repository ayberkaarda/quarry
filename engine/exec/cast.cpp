#include "engine/exec/cast.hpp"

#include "engine/common/arithmetic.hpp"
#include "engine/common/calendar.hpp"
#include "engine/common/text.hpp"
#include "engine/exec/kernels.hpp"

#include <cmath>
#include <format>
#include <limits>
#include <memory>
#include <string>
#include <type_traits>

namespace quarry::exec {

namespace {

struct Conversion {
    const Vector& input;
    const Type& type;
    const DataChunk& chunk;
    const SelectionVector& selection;
    SourceRange where;
    bool to_compare = false;

    template <class From, class To, class Function>
    [[nodiscard]] Vector map_values(Function function) const {
        return map<To, From>(type, chunk, selection, function, input);
    }

    /// `function(value, result)` returns whether the value does not fit.
    template <class From, class To, class Function>
    [[nodiscard]] Result<Vector> checked(Function function) const {
        std::optional<std::size_t> failed;
        Vector result = checked_map<To, From>(type, chunk, selection, failed, function, input);
        if (!failed)
            return result;
        return fail(ErrorCode::overflow,
                    std::format("{} does not fit in {}", to_text(input, *failed), type.to_string()),
                    "cast to a larger type", where);
    }
};

Vector to_varchar(const Conversion& job) {
    Vector result = Vector::create(job.type, job.chunk.size);
    const std::uint8_t* const validity = merge_validity(result, job.selection, job.input);
    auto arena = std::make_shared<TextArena>();
    auto* const values = result.mutable_values<std::string_view>();
    dispatch(job.input.type().physical(), [&]<class T>() {
        std::string text;
        job.selection.for_each([&](std::size_t row) {
            if (validity != nullptr && validity[row] == 0)
                return;
            text.clear();
            write_value<T>(text, job.input.type(), job.input.at<T>(row));
            values[row] = arena->add(text);
        });
    });
    result.keep(std::move(arena));
    return result;
}

Result<Vector> from_varchar(const Conversion& job) {
    return dispatch(job.type.physical(), [&]<class T>() -> Result<Vector> {
        std::optional<std::size_t> failed;
        std::string_view reason;
        Vector result = checked_map<T, std::string_view>(
            job.type, job.chunk, job.selection, failed,
            [&](const std::string_view& text, T& value) {
                const auto read = read_value<T>(text, job.type);
                if (read) {
                    value = *read;
                    return false;
                }
                reason = read.error();
                return true;
            },
            job.input);
        if (!failed)
            return result;
        const auto text = job.input.at<std::string_view>(*failed);
        if (const auto read = read_value<T>(text, job.type); !read)
            reason = read.error();
        return fail(ErrorCode::conversion,
                    std::format("'{}' cannot be read as {}: {}", text, job.type.to_string(), reason), {},
                    job.where);
    });
}

template <class T>
constexpr Int128 widen(const T& value) {
    if constexpr (std::is_same_v<T, Int128>) {
        return value;
    } else {
        return std::int64_t{value};
    }
}

template <class To, class From>
constexpr bool narrow(From value, To& result) {
    if constexpr (std::is_same_v<To, Int128>) {
        result = Int128(value);
        return false;
    } else if constexpr (std::is_same_v<From, Int128>) {
        result = static_cast<To>(static_cast<std::int64_t>(value.low()));
        return Int128(result) != value;
    } else {
        result = static_cast<To>(value);
        return std::int64_t{result} != std::int64_t{value};
    }
}

/// Between whole numbers and decimals. Rounds half away from zero.
template <class From, class To>
Result<Vector> rescale(const Conversion& job) {
    const int before = job.input.type().scale;
    const int after = job.type.scale;
    // Whole numbers have no width; for them the size of the type is the limit.
    const bool bounded = job.type.is(TypeId::decimal);
    const Int128 bound = bounded ? power_of_ten(job.type.width) : Int128::max();
    const Int128 lowest = checked_negate(bound).value_or(Int128::min());
    if constexpr (!std::is_same_v<From, Int128> && std::is_same_v<To, std::int64_t>) {
        if (after >= before && after - before <= max_short_decimal_width && bounded) {
            const std::int64_t factor =
                static_cast<std::int64_t>(power_of_ten(static_cast<std::size_t>(after - before)).low());
            const auto limit = static_cast<std::int64_t>(bound.low());
            return job.checked<From, To>([factor, limit](const From& value, To& result) {
                const bool wrong = arithmetic::multiply(std::int64_t{value}, factor, result);
                return wrong || result >= limit || result <= -limit;
            });
        }
    }
    const Int128 factor = power_of_ten(static_cast<std::size_t>(std::abs(after - before)));
    if constexpr (std::is_same_v<To, Int128>) {
        if (job.to_compare && after >= before) {
            return job.map_values<From, To>([&](const From& value) {
                const Int128 whole = widen(value);
                const auto wide = checked_multiply(whole, factor);
                if (!wide || (bounded && (*wide >= bound || *wide <= lowest)))
                    return whole.is_negative() ? Int128::min() : Int128::max();
                return *wide;
            });
        }
    }
    if (after >= before) {
        return job.checked<From, To>([&](const From& value, To& result) {
            const auto wide = checked_multiply(widen(value), factor);
            if (!wide || (bounded && (*wide >= bound || *wide <= lowest)))
                return true;
            return narrow(*wide, result);
        });
    }
    const Int128 half =
        checked_multiply(power_of_ten(static_cast<std::size_t>(before - after - 1)), 5).value_or(Int128());
    const Int128 minus_half = checked_negate(half).value_or(Int128());
    return job.checked<From, To>([&](const From& value, To& result) {
        const DivisionResult division = checked_divide(widen(value), factor).value_or(DivisionResult{});
        Int128 rounded = division.quotient;
        if (division.remainder >= half)
            rounded = checked_add(rounded, 1).value_or(rounded);
        if (division.remainder <= minus_half)
            rounded = checked_subtract(rounded, 1).value_or(rounded);
        if (bounded && (rounded >= bound || rounded <= lowest))
            return true;
        return narrow(rounded, result);
    });
}

template <class To>
Result<Vector> from_double(const Conversion& job) {
    if constexpr (std::is_same_v<To, Int128>) {
        const double factor = power_of_ten(job.type.scale).to_double();
        const Int128 bound = power_of_ten(job.type.width);
        return job.checked<double, To>([&](const double& value, To& result) {
            const double scaled = std::round(value * factor);
            static constexpr double two_to_64 = 18'446'744'073'709'551'616.0;
            if (!(std::abs(scaled) < bound.to_double()))
                return true;
            const double high = std::floor(std::abs(scaled) / two_to_64);
            const double low = std::abs(scaled) - high * two_to_64;
            result = Int128::from_magnitude(
                         {.low = static_cast<std::uint64_t>(low), .high = static_cast<std::uint64_t>(high)},
                         scaled < 0)
                         .value_or(Int128());
            return false;
        });
    } else if (job.type.is(TypeId::decimal)) {
        const double factor = power_of_ten(job.type.scale).to_double();
        const double bound = power_of_ten(job.type.width).to_double();
        return job.checked<double, To>([=](const double& value, To& result) {
            const double scaled = std::round(value * factor);
            if (!(std::abs(scaled) < bound))
                return true;
            result = static_cast<To>(scaled);
            return false;
        });
    } else {
        // Two to the power of 31 or 63: the first number that is too large.
        const double bound = -static_cast<double>(std::numeric_limits<To>::min());
        return job.checked<double, To>([bound](const double& value, To& result) {
            const double whole = std::nearbyint(value);
            if (!(whole >= -bound && whole < bound))
                return true;
            result = static_cast<To>(whole);
            return false;
        });
    }
}

template <class From>
Vector to_double(const Conversion& job) {
    if constexpr (std::is_same_v<From, Int128>) {
        const double factor = power_of_ten(job.input.type().scale).to_double();
        return job.map_values<From, double>(
            [factor](const From& value) { return value.to_double() / factor; });
    } else {
        const double factor = power_of_ten(job.input.type().scale).to_double();
        return job.map_values<From, double>(
            [factor](const From& value) { return static_cast<double>(value) / factor; });
    }
}

Result<Vector> convert(const Conversion& job) {
    const Type& from = job.input.type();
    const Type& to = job.type;
    if (to.is(TypeId::varchar))
        return to_varchar(job);
    if (from.is(TypeId::varchar))
        return from_varchar(job);
    if (from.is(TypeId::date)) {
        return job.map_values<std::int32_t, std::int64_t>(
            [](std::int32_t days) { return days * calendar::microseconds_per_day; });
    }
    if (from.is(TypeId::timestamp)) {
        return job.map_values<std::int64_t, std::int32_t>(
            [](std::int64_t value) { return calendar::day_of(value); });
    }
    if (to.is(TypeId::boolean)) {
        return dispatch(from.physical(), [&]<class T>() -> Result<Vector> {
            return job.map_values<T, std::uint8_t>([](const T& value) { return truth(value != T{}); });
        });
    }
    return dispatch(from.physical(), [&]<class From>() -> Result<Vector> {
        if constexpr (std::is_same_v<From, std::string_view>) {
            return job.input;
        } else {
            return dispatch(to.physical(), [&]<class To>() -> Result<Vector> {
                if constexpr (std::is_same_v<To, std::string_view> || std::is_same_v<To, std::uint8_t> ||
                              (std::is_same_v<To, double> && std::is_same_v<From, double>)) {
                    return job.input;
                } else if constexpr (std::is_same_v<To, double>) {
                    return to_double<From>(job);
                } else if constexpr (std::is_same_v<From, double>) {
                    return from_double<To>(job);
                } else {
                    return rescale<From, To>(job);
                }
            });
        }
    });
}

Result<Vector> cast(const Conversion& job) {
    const Vector& input = job.input;
    const Type& type = job.type;
    const Type& from = input.type();
    if (from == type)
        return input;
    if (from.is(TypeId::null))
        return Vector::null(type);
    if (from.is(TypeId::decimal) && type.is(TypeId::decimal) && from.scale == type.scale &&
        from.width <= type.width && from.physical() == type.physical()) {
        return input.as(type);
    }
    if (!input.is_constant())
        return convert(job);
    if (job.selection.empty())
        return Vector::null(type);
    DataChunk one;
    one.size = 1;
    QUARRY_TRY(result, convert({input, type, one, SelectionVector::all(1), job.where, job.to_compare}));
    result.set_constant();
    return result;
}

} // namespace

Result<Vector> cast_vector(const Vector& input, const Type& type, const DataChunk& chunk,
                           const SelectionVector& selection, SourceRange where) {
    return cast({input, type, chunk, selection, where});
}

Result<Vector> cast_to_compare(const Vector& input, const Type& type, const DataChunk& chunk,
                               const SelectionVector& selection) {
    return cast({input, type, chunk, selection, {}, true});
}

} // namespace quarry::exec

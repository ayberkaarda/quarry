#include "random_values.hpp"

#include "engine/common/calendar.hpp"

#include <algorithm>
#include <bit>
#include <limits>
#include <string>
#include <type_traits>
#include <vector>

namespace quarry::test {

namespace {

// The distributions of the standard library differ between systems, so they are not used.
std::size_t below(Random& random, std::size_t limit) { return static_cast<std::size_t>(random() % limit); }

template <class T>
T smallest(const Type& type) {
    if constexpr (std::is_same_v<T, Int128>) {
        return *checked_add(*checked_negate(power_of_ten(type.width)), Int128(1));
    } else {
        if (type.is(TypeId::date))
            return static_cast<T>(calendar::first_day);
        if (type.is(TypeId::timestamp))
            return static_cast<T>(calendar::first_day * calendar::microseconds_per_day);
        if (type.is(TypeId::decimal))
            return static_cast<T>(1 - static_cast<std::int64_t>(power_of_ten(type.width).low()));
        return std::numeric_limits<T>::min();
    }
}
template <class T>
T largest(const Type& type) {
    if constexpr (std::is_same_v<T, Int128>) {
        return *checked_subtract(power_of_ten(type.width), Int128(1));
    } else {
        if (type.is(TypeId::date))
            return static_cast<T>(calendar::last_day);
        if (type.is(TypeId::timestamp))
            return static_cast<T>((calendar::last_day + std::int64_t{1}) * calendar::microseconds_per_day -
                                  1);
        if (type.is(TypeId::decimal))
            return static_cast<T>(static_cast<std::int64_t>(power_of_ten(type.width).low()) - 1);
        return std::numeric_limits<T>::max();
    }
}

/// Any value of the type, or one of the values at its ends.
template <class T>
T any(Random& random, const Type& type, bool extreme, std::vector<std::unique_ptr<std::string>>& texts) {
    if constexpr (std::is_same_v<T, std::uint8_t>) {
        return static_cast<T>(below(random, 2));
    } else if constexpr (std::is_same_v<T, double>) {
        static constexpr std::array ends = {0.0,
                                            -0.0,
                                            std::numeric_limits<double>::infinity(),
                                            -std::numeric_limits<double>::infinity(),
                                            std::numeric_limits<double>::quiet_NaN(),
                                            std::numeric_limits<double>::denorm_min(),
                                            std::numeric_limits<double>::max()};
        if (extreme)
            return ends[below(random, ends.size())];
        return static_cast<double>(static_cast<std::int64_t>(random())) / 1e6;
    } else if constexpr (std::is_same_v<T, std::string_view>) {
        static constexpr std::array<std::string_view, 6> parts = {
            "a", "radio", "\xc3\xbc", "\xf0\x9f\x8e\xb5", " ", "0123456789"};
        std::string text;
        const std::size_t kind = below(random, 8);
        const std::size_t length = !extreme ? below(random, 9) : kind == 0 ? 3'000 : kind < 4 ? 0 : 1;
        for (std::size_t index = 0; index < length; ++index)
            text += parts[below(random, parts.size())];
        texts.push_back(std::make_unique<std::string>(std::move(text)));
        return *texts.back();
    } else {
        if (extreme) {
            const std::size_t kind = below(random, 4);
            return kind == 0   ? smallest<T>(type)
                   : kind == 1 ? largest<T>(type)
                               : T(static_cast<std::int32_t>(kind) - 2);
        }
        if constexpr (std::is_same_v<T, Int128>) {
            Int128 value(static_cast<std::int64_t>(random() >> (1 + below(random, 62))), random());
            if (below(random, 2) == 0)
                value = *checked_negate(value);
            return value > largest<T>(type) || value < smallest<T>(type) ? Int128(1) : value;
        } else {
            const auto low = static_cast<std::int64_t>(smallest<T>(type));
            const auto high = static_cast<std::int64_t>(largest<T>(type));
            const auto range = static_cast<std::uint64_t>(high) - static_cast<std::uint64_t>(low);
            const std::uint64_t step = range == UINT64_MAX ? random() : random() % (range + 1);
            return static_cast<T>(static_cast<std::int64_t>(static_cast<std::uint64_t>(low) + step));
        }
    }
}

template <class T>
std::vector<T> values(Random& random, const Type& type, Shape shape, std::size_t rows,
                      std::vector<std::unique_ptr<std::string>>& texts) {
    const auto next = [&](bool extreme) { return any<T>(random, type, extreme, texts); };
    std::vector<T> result;
    result.reserve(rows);
    std::vector<T> few;
    for (int index = 0; index < 5; ++index)
        few.push_back(next(false));
    std::size_t left = 0;
    while (result.size() < rows) {
        switch (shape) {
        case Shape::few:
            result.push_back(few[below(random, few.size())]);
            break;
        case Shape::runs:
            if (left == 0) {
                left = 1 + below(random, 500);
                few[0] = next(false);
            }
            --left;
            result.push_back(few[0]);
            break;
        case Shape::extremes:
            result.push_back(next(true));
            break;
        case Shape::same:
            result.push_back(few[0]);
            break;
        case Shape::nearly_same: // what a sample does not see
            result.push_back(result.size() + 7 == rows ? few[1] : few[0]);
            break;
        default:
            result.push_back(next(false));
        }
    }
    if (shape == Shape::sorted)
        std::ranges::sort(result, [](const T& a, const T& b) { return order<T>(a, b) < 0; });
    return result;
}

} // namespace

std::shared_ptr<const Column> random_column(Random& random, Type type, Shape shape, Nulls nulls,
                                            std::size_t rows) {
    auto column = std::make_shared<Column>(type);
    dispatch(type.physical(), [&]<class T>() {
        std::vector<std::unique_ptr<std::string>> texts;
        for (const T& value : values<T>(random, type, shape, rows, texts)) {
            const std::size_t dice = below(random, 100);
            const bool null = type.is(TypeId::null) || nulls == Nulls::all ||
                              (nulls == Nulls::some && dice < 3) || (nulls == Nulls::many && dice < 80);
            if (null) {
                column->append_null();
            } else {
                column->append_value(value);
            }
        }
    });
    return column;
}

bool same_bits(const Vector& a, std::size_t a_row, const Vector& b, std::size_t b_row) {
    if (a.is_valid(a_row) != b.is_valid(b_row))
        return false;
    if (!a.is_valid(a_row))
        return true;
    return dispatch(a.type().physical(), [&]<class T>() {
        if constexpr (std::is_same_v<T, double>) {
            return std::bit_cast<std::uint64_t>(a.at<T>(a_row)) ==
                   std::bit_cast<std::uint64_t>(b.at<T>(b_row));
        } else {
            return a.at<T>(a_row) == b.at<T>(b_row);
        }
    });
}

} // namespace quarry::test

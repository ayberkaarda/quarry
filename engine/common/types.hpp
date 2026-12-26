#pragma once

#include "engine/common/error.hpp"
#include "engine/common/int128.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace quarry {

enum class TypeId : std::uint8_t {
    null, // the type of the word NULL until something else decides
    boolean,
    integer,
    bigint,
    decimal,
    real, // DOUBLE
    date,
    timestamp,
    varchar,
};

/// How values lie in memory.
enum class PhysicalType : std::uint8_t { boolean, int32, int64, int128, real, text };

inline constexpr std::uint8_t max_decimal_width = 38;
/// Decimals up to this width fit into 64 bits.
inline constexpr std::uint8_t max_short_decimal_width = 18;

struct Type {
    TypeId id = TypeId::null;
    std::uint8_t width = 0; // of a decimal: all digits
    std::uint8_t scale = 0; // of a decimal: digits after the point

    [[nodiscard]] static constexpr Type decimal(std::uint8_t width, std::uint8_t scale) {
        return {TypeId::decimal, width, scale};
    }

    [[nodiscard]] constexpr bool is(TypeId other) const { return id == other; }
    [[nodiscard]] constexpr bool is_whole() const { return id == TypeId::integer || id == TypeId::bigint; }
    [[nodiscard]] constexpr bool is_number() const {
        return is_whole() || id == TypeId::decimal || id == TypeId::real;
    }
    [[nodiscard]] constexpr PhysicalType physical() const {
        switch (id) {
        case TypeId::null:
        case TypeId::boolean:
            return PhysicalType::boolean;
        case TypeId::integer:
        case TypeId::date:
            return PhysicalType::int32;
        case TypeId::bigint:
        case TypeId::timestamp:
            return PhysicalType::int64;
        case TypeId::decimal:
            return width <= max_short_decimal_width ? PhysicalType::int64 : PhysicalType::int128;
        case TypeId::real:
            return PhysicalType::real;
        case TypeId::varchar:
            break;
        }
        return PhysicalType::text;
    }

    /// As in SQL, for example DECIMAL(15,2).
    [[nodiscard]] std::string to_string() const;
    /// Reads the name of a type and its parameters. The name is in lower case.
    [[nodiscard]] static Result<Type> from_name(std::string_view name,
                                                const std::vector<std::uint32_t>& parameters);

    friend bool operator==(const Type&, const Type&) = default;
};

/// Calls `function` with the C++ type of the values: function.template operator()<T>().
template <class Function>
decltype(auto) dispatch(PhysicalType type, Function&& function) {
    switch (type) {
    case PhysicalType::boolean:
        return function.template operator()<std::uint8_t>();
    case PhysicalType::int32:
        return function.template operator()<std::int32_t>();
    case PhysicalType::int64:
        return function.template operator()<std::int64_t>();
    case PhysicalType::int128:
        return function.template operator()<Int128>();
    case PhysicalType::real:
        return function.template operator()<double>();
    case PhysicalType::text:
        break;
    }
    return function.template operator()<std::string_view>();
}

inline constexpr auto powers_of_ten = [] {
    std::array<Int128, max_decimal_width + 1> powers{};
    powers[0] = 1;
    for (std::size_t index = 1; index < powers.size(); ++index) {
        powers[index] = checked_multiply(powers[index - 1], 10).value_or(Int128());
    }
    return powers;
}();
[[nodiscard]] constexpr Int128 power_of_ten(std::size_t exponent) { return powers_of_ten[exponent]; }

/// A column of a table or of a result.
struct ColumnInfo {
    std::string name;
    Type type;

    friend bool operator==(const ColumnInfo&, const ColumnInfo&) = default;
};

} // namespace quarry

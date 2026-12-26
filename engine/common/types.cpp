#include "engine/common/types.hpp"

#include <format>

namespace quarry {

std::string Type::to_string() const {
    switch (id) {
    case TypeId::null:
        return "NULL";
    case TypeId::boolean:
        return "BOOLEAN";
    case TypeId::integer:
        return "INTEGER";
    case TypeId::bigint:
        return "BIGINT";
    case TypeId::decimal:
        return std::format("DECIMAL({},{})", width, scale);
    case TypeId::real:
        return "DOUBLE";
    case TypeId::date:
        return "DATE";
    case TypeId::timestamp:
        return "TIMESTAMP";
    case TypeId::varchar:
        break;
    }
    return "VARCHAR";
}

Result<Type> Type::from_name(std::string_view name, const std::vector<std::uint32_t>& parameters) {
    struct Entry {
        std::string_view name;
        TypeId id;
    };
    static constexpr auto known = std::to_array<Entry>({
        {"boolean", TypeId::boolean},
        {"bool", TypeId::boolean},
        {"integer", TypeId::integer},
        {"int", TypeId::integer},
        {"int4", TypeId::integer},
        {"bigint", TypeId::bigint},
        {"int8", TypeId::bigint},
        {"decimal", TypeId::decimal},
        {"numeric", TypeId::decimal},
        {"double", TypeId::real},
        {"float8", TypeId::real},
        {"date", TypeId::date},
        {"timestamp", TypeId::timestamp},
        {"varchar", TypeId::varchar},
        {"text", TypeId::varchar},
        {"string", TypeId::varchar},
    });
    static constexpr auto others = std::to_array<std::array<std::string_view, 2>>({
        {"smallint", "use INTEGER"},
        {"tinyint", "use INTEGER"},
        {"hugeint", "use DECIMAL(38,0)"},
        {"real", "use DOUBLE"},
        {"float", "use DOUBLE"},
        {"float4", "use DOUBLE"},
        {"char", "use VARCHAR"},
        {"character", "use VARCHAR"},
        {"bpchar", "use VARCHAR"},
        {"time", "use TIMESTAMP"},
        {"timestamptz", "use TIMESTAMP"},
        {"interval", "an interval can only be added to a date or taken from it"},
        {"json", "use VARCHAR"},
        {"uuid", "use VARCHAR"},
        {"blob", ""},
    });
    for (const auto& [text, hint] : others) {
        if (text == name) {
            return fail(ErrorCode::unsupported, std::format("the type {} is not supported", name),
                        std::string(hint));
        }
    }
    for (const auto& [text, id] : known) {
        if (text != name)
            continue;
        if (id != TypeId::decimal) {
            if (parameters.empty())
                return Type{id};
            return fail(ErrorCode::unsupported,
                        std::format("{} with a length or precision is not supported", Type{id}.to_string()),
                        std::format("write {} alone", Type{id}.to_string()));
        }
        if (parameters.empty())
            return decimal(max_short_decimal_width, 3);
        const std::uint32_t width = parameters[0];
        const std::uint32_t scale = parameters.size() > 1 ? parameters[1] : 0;
        if (parameters.size() > 2 || width < 1 || width > max_decimal_width || scale > width) {
            return fail(ErrorCode::binding, "this DECIMAL is not possible",
                        "DECIMAL(digits, digits after the point) has 1 to 38 digits");
        }
        return decimal(static_cast<std::uint8_t>(width), static_cast<std::uint8_t>(scale));
    }
    return fail(ErrorCode::binding, std::format("there is no type {}", name),
                "BOOLEAN, INTEGER, BIGINT, DECIMAL, DOUBLE, DATE, TIMESTAMP and VARCHAR are available");
}

} // namespace quarry

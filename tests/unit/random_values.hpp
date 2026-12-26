#pragma once

#include "engine/common/column.hpp"
#include "engine/common/types.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <random>
#include <string_view>

/// Columns with random values in the shapes that matter for storage.
namespace quarry::test {

enum class Shape : std::uint8_t { few, runs, sorted, random, extremes, same, nearly_same };
inline constexpr std::array all_shapes = {Shape::few,      Shape::runs, Shape::sorted,     Shape::random,
                                          Shape::extremes, Shape::same, Shape::nearly_same};
enum class Nulls : std::uint8_t { none, some, many, all };
inline constexpr std::array all_nulls = {Nulls::none, Nulls::some, Nulls::many, Nulls::all};

inline constexpr std::array all_types = {
    Type{TypeId::boolean},   Type{TypeId::integer}, Type{TypeId::bigint}, Type::decimal(4, 1),
    Type::decimal(18, 2),    Type::decimal(38, 10), Type{TypeId::real},   Type{TypeId::date},
    Type{TypeId::timestamp}, Type{TypeId::varchar}, Type{TypeId::null}};

using Random = std::mt19937_64;

[[nodiscard]] std::shared_ptr<const Column> random_column(Random& random, Type type, Shape shape, Nulls nulls,
                                                          std::size_t rows);

/// Whether two values are the same bits, or both null.
[[nodiscard]] bool same_bits(const Vector& a, std::size_t a_row, const Vector& b, std::size_t b_row);

} // namespace quarry::test

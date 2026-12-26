#pragma once

#include "engine/common/vector.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <tuple>
#include <utility>

/// Loops over vectors. A kernel is a function on single values; it never sees a
/// null, unless it asks for the validity itself.
namespace quarry::exec {

/// A BOOLEAN as it lies in a vector.
constexpr std::uint8_t truth(bool value) { return value ? 1 : 0; }

/// The values of a vector, where a constant looks like a column of equal values.
template <class T>
class Reader {
  public:
    explicit Reader(const Vector& vector)
        : values_(vector.values<T>()), mask_(vector.is_constant() ? 0 : ~std::size_t{0}) {}
    [[nodiscard]] const T& operator[](std::size_t row) const { return values_[row & mask_]; }

  private:
    const T* values_;
    std::size_t mask_;
};

/// Copies which rows are null: a result is null if one of the inputs is.
/// Returns null if no input can be.
template <class... Vectors>
std::uint8_t* merge_validity(Vector& result, const SelectionVector& selection, const Vectors&... inputs) {
    if ((!inputs.has_validity() && ...))
        return nullptr;
    std::uint8_t* const validity = result.mutable_validity();
    const auto merge = [&](const Vector& input) {
        if (!input.has_validity())
            return;
        selection.for_each([&](std::size_t row) { validity[row] &= input.validity()[input.index(row)]; });
    };
    (merge(inputs), ...);
    return validity;
}

/// result[row] = function(inputs[row]...) for the selected rows.
template <class R, class... Args, class Function, class... Vectors>
Vector map(const Type& type, const DataChunk& chunk, const SelectionVector& selection, Function function,
           const Vectors&... inputs) {
    Vector result = Vector::create(type, chunk.size);
    const std::uint8_t* const validity = merge_validity(result, selection, inputs...);
    R* const values = result.mutable_values<R>();
    const std::tuple<Reader<Args>...> readers{Reader<Args>(inputs)...};
    std::apply(
        [&](const auto&... reader) {
            if (validity == nullptr) {
                selection.for_each([&](std::size_t row) { values[row] = function(reader[row]...); });
            } else {
                selection.for_each([&](std::size_t row) {
                    if (validity[row] != 0)
                        values[row] = function(reader[row]...);
                });
            }
        },
        readers);
    return result;
}

/// Like map, but `function(inputs[row]..., result)` returns true if the result
/// is wrong. `failed` is then the first such row.
template <class R, class... Args, class Function, class... Vectors>
Vector checked_map(const Type& type, const DataChunk& chunk, const SelectionVector& selection,
                   std::optional<std::size_t>& failed, Function function, const Vectors&... inputs) {
    bool wrong = false;
    Vector result = map<R, Args...>(
        type, chunk, selection,
        [&](const Args&... args) {
            R value{};
            wrong |= function(args..., value);
            return value;
        },
        inputs...);
    if (!wrong)
        return result;
    const std::tuple<Reader<Args>...> readers{Reader<Args>(inputs)...};
    selection.for_each([&](std::size_t row) {
        if (failed || !result.is_valid(row))
            return;
        R value{};
        if (std::apply([&](const auto&... reader) { return function(reader[row]..., value); }, readers))
            failed = row;
    });
    return result;
}

} // namespace quarry::exec

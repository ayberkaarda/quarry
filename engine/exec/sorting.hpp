#pragma once

#include "engine/common/error.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace quarry::exec {

/// More values than these need room for as many again while they are sorted.
inline constexpr std::size_t sorted_in_place = 8'192;

/// The memory for so many values that `sort_checked` will sort.
template <class T>
[[nodiscard]] constexpr std::uint64_t sorting_cost(std::size_t count) {
    return std::uint64_t{count} * sizeof(T) * (count > sorted_in_place ? 2 : 1);
}

/// Sorts like std::sort, but asks `check` every few milliseconds whether it has to stop.
template <class T, class Less, class Check>
[[nodiscard]] Result<void> sort_checked(std::vector<T>& values, Less less, Check check) {
    // Rows with long texts that begin in the same way take about a microsecond each.
    static constexpr std::size_t run = sorted_in_place;
    for (std::size_t begin = 0; begin < values.size(); begin += run) {
        QUARRY_CHECK(check());
        const auto first = values.begin() + static_cast<std::ptrdiff_t>(begin);
        std::sort(first, first + static_cast<std::ptrdiff_t>(std::min(run, values.size() - begin)), less);
    }
    std::vector<T> merged;
    for (std::size_t size = run; size < values.size(); size *= 2) {
        merged.clear();
        merged.reserve(values.size());
        for (std::size_t begin = 0; begin < values.size(); begin += 2 * size) {
            const std::size_t middle = std::min(begin + size, values.size());
            const std::size_t end = std::min(middle + size, values.size());
            std::size_t left = begin;
            std::size_t right = middle;
            while (left < middle || right < end) {
                if (merged.size() % run == 0)
                    QUARRY_CHECK(check());
                const bool from_right = left == middle || (right < end && less(values[right], values[left]));
                merged.push_back(values[from_right ? right++ : left++]);
            }
        }
        values.swap(merged);
    }
    return {};
}

} // namespace quarry::exec

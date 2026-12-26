#pragma once

#include "engine/bind/plan.hpp"
#include "engine/opt/cost_constants.hpp"

#include <algorithm>
#include <cmath>

/// What a step is expected to take, in nanoseconds of one thread. The formulas are short, and their
/// constants were measured once by bench/calibrate.py. So a plan depends on the rows and
/// never on the machine. docs/internals/optimiser.md explains them.
namespace quarry::opt::cost {

/// Copying one value of a column.
[[nodiscard]] inline double copy(const Type& type) {
    return type.is(TypeId::varchar) ? constants::copy_text : constants::copy_number;
}

/// Computing an expression for one row. Columns and constants cost nothing.
[[nodiscard]] double compute(const bind::Expression& expression);

/// A hash join, or all pairs if there is no key.
struct JoinSize {
    double probe = 0; // rows of the left side
    double build = 0; // rows of the right side
    double keys = 0;
    double pairs = 0;       // that are looked at after the keys
    double output = 0;      // rows
    double build_copy = 0;  // nanoseconds to copy one row of the right side
    double output_copy = 0; // nanoseconds to copy one row of the result
    double condition = 0;   // nanoseconds to check one pair
};
[[nodiscard]] inline double join(const JoinSize& size) {
    // A table that is larger than the cache needs more time for each look.
    const double looks = std::max(0.0, std::log2(size.build / constants::cached_rows));
    const double key = size.keys * constants::key + (size.keys > 0 ? looks * constants::cache : 0);
    return (size.build * (constants::build_row + key + size.build_copy)) +
           (size.probe * (constants::probe_row + key)) + (size.pairs * (constants::pair + size.condition)) +
           (size.output * size.output_copy);
}

[[nodiscard]] inline double sort(double rows, double keys) {
    return rows * std::log2(std::max(rows, 2.0)) * constants::compare * std::max(keys, 1.0);
}

} // namespace quarry::opt::cost

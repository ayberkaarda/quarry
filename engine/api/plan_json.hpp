#pragma once

#include "engine/exec/trace.hpp"
#include "engine/opt/optimiser.hpp"
#include "engine/sql/ast.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace quarry {

/// Changes only with the form of the document. A new part that is optional does not count.
inline constexpr int plan_json_version = 4;

struct PlanDocument {
    std::string_view query;
    const sql::Query& syntax;
    const opt::Settings& settings;
    const opt::Optimised& optimised;
    /// What the steps have done and how long all of them took, if the query has run.
    const exec::QueryTrace* trace = nullptr;
    std::chrono::nanoseconds time{};
    std::size_t threads = 1;
    std::uint64_t memory_limit = 0;
};

/// The plan, every decision and the measurements, as schema/plan.schema.json says.
[[nodiscard]] std::string plan_json(const PlanDocument& document);

/// How many rows a LIMIT has taken away before they came to each step. An estimate is about them too.
[[nodiscard]] std::vector<std::uint64_t> rows_left_out(const bind::Plan& plan, const exec::QueryTrace& trace);

/// How far an estimate is from what came out, as a factor of at least 1. Both count as at least one row.
[[nodiscard]] double q_error(double estimated, double actual);

} // namespace quarry

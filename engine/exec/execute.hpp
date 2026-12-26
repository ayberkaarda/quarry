#pragma once

#include "engine/bind/plan.hpp"
#include "engine/common/cancel.hpp"
#include "engine/common/workers.hpp"
#include "engine/exec/pipeline.hpp"
#include "engine/storage/spill.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>

namespace quarry::exec {

[[nodiscard]] std::vector<Type> types_of(const std::vector<bind::PlanColumn>& columns);

/// Runs a plan after `place_columns` and pushes its rows into `stage`, until it wants no
/// more. The rows have the same order for every number of threads, vector size and memory limit:
/// it is the order of the morsels, and in each of them the one in which they are pushed.
[[nodiscard]] Result<void> execute(const bind::Plan& plan, const ExecuteOptions& options, Stage& stage);

} // namespace quarry::exec

#pragma once

#include "engine/bind/plan.hpp"
#include "engine/common/vector.hpp"

namespace quarry::exec {

/// Takes the chunks of the step before it.
class Sink {
  public:
    Sink() = default;
    Sink(const Sink&) = delete;
    Sink& operator=(const Sink&) = delete;
    Sink(Sink&&) = delete;
    Sink& operator=(Sink&&) = delete;
    virtual ~Sink() = default;

    /// Returns whether more chunks are wanted. The chunk may have no rows left.
    [[nodiscard]] virtual Result<bool> push(DataChunk chunk) = 0;
};

struct ExecuteOptions {
    /// Rows in a chunk, at least 1. It never changes a result.
    std::size_t vector_size = default_vector_size;
};

/// Fails if a step cannot keep this many rows.
[[nodiscard]] Result<void> check_rows(std::size_t rows);

/// Runs a plan after `place_columns` and pushes its rows into `sink`. Returns whether the sink still
/// wanted more.
[[nodiscard]] Result<bool> execute(const bind::Plan& plan, const ExecuteOptions& options, Sink& sink);

} // namespace quarry::exec

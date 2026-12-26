#pragma once

#include "engine/bind/plan.hpp"
#include "engine/common/vector.hpp"

namespace quarry::exec {

/// Takes the chunks of the step before it. Every sink says for itself whether it
/// still wants rows. That a step gives no more rows never says why: its input may
/// be at an end, or a LIMIT inside of it may be full. So whoever has rows left, for
/// example at the end of a full join, asks the sink that would get them.
class Sink {
  public:
    Sink() = default;
    Sink(const Sink&) = delete;
    Sink& operator=(const Sink&) = delete;
    Sink(Sink&&) = delete;
    Sink& operator=(Sink&&) = delete;
    virtual ~Sink() = default;

    /// The chunk may have no rows left.
    [[nodiscard]] virtual Result<void> push(DataChunk chunk) = 0;
    /// False if no further row can change the result, here and in all steps after this.
    /// A step that only passes rows on asks the next one.
    [[nodiscard]] virtual bool wants_more() const = 0;
};

class Tracer;

struct ExecuteOptions {
    /// Rows in a chunk, at least 1. It never changes a result.
    std::size_t vector_size = default_vector_size;
    /// Measures the steps, if there is one. It is made for the same plan.
    Tracer* tracer = nullptr;
};

[[nodiscard]] std::vector<Type> types_of(const std::vector<bind::PlanColumn>& columns);

/// Fails if a step cannot keep this many rows.
[[nodiscard]] Result<void> check_rows(std::size_t rows);

/// Runs a plan after `place_columns` and pushes its rows into `sink`, until
/// it wants no more.
[[nodiscard]] Result<void> execute(const bind::Plan& plan, const ExecuteOptions& options, Sink& sink);

} // namespace quarry::exec

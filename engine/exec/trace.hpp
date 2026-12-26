#pragma once

#include "engine/bind/plan.hpp"
#include "engine/exec/execute.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace quarry::exec {

/// What reading a table in a file has cost and what it has saved. A segment is
/// skipped if the zone maps or the different values of the row group show that no row
/// can be true, or if no row was left for which its column was needed.
struct FileTrace {
    std::uint64_t groups_read = 0;
    std::uint64_t groups_skipped = 0; // by their zone maps alone
    std::uint64_t segments_read = 0;
    std::uint64_t segments_skipped = 0;
    std::uint64_t bytes_read = 0;
};

/// What one step of a plan has done.
struct StepTrace {
    std::uint64_t rows = 0; // that it has given to the next step
    std::uint64_t chunks = 0;
    std::chrono::nanoseconds time{}; // without the steps before and after it
    std::optional<FileTrace> file;   // of a scan of a file
};

/// Measures the steps of one plan while it runs.
class Tracer {
  public:
    explicit Tracer(const bind::Plan& plan);

    /// In the order in which `describe` lists them.
    [[nodiscard]] const std::vector<StepTrace>& steps() const { return steps_; }
    [[nodiscard]] StepTrace& step(const bind::Plan& plan) { return steps_[numbers_.at(&plan)]; }

    /// While it lives, the time belongs to a step. Then it belongs to the one before
    /// again. Does nothing without a tracer.
    class Timer {
      public:
        Timer(Tracer* tracer, StepTrace* step) : tracer_(tracer) {
            if (tracer_ != nullptr)
                before_ = tracer_->turn_to(step);
        }
        ~Timer() {
            if (tracer_ != nullptr)
                tracer_->turn_to(before_);
        }
        Timer(const Timer&) = delete;
        Timer(Timer&&) = delete;
        Timer& operator=(const Timer&) = delete;
        Timer& operator=(Timer&&) = delete;

        /// The step that had the time before.
        [[nodiscard]] StepTrace* before() const { return before_; }

      private:
        Tracer* tracer_;
        StepTrace* before_ = nullptr;
    };

  private:
    void add(const bind::Plan& plan);
    StepTrace* turn_to(StepTrace* step);

    std::vector<StepTrace> steps_;
    std::unordered_map<const bind::Plan*, std::size_t> numbers_;
    StepTrace* current_ = nullptr;
    std::chrono::steady_clock::time_point since_;
};

/// Counts what a step gives, and lets the time of the next step begin.
class TraceSink : public Sink {
  public:
    TraceSink(Tracer& tracer, StepTrace& step, StepTrace* next_step, Sink& next)
        : tracer_(tracer), step_(step), next_step_(next_step), next_(next) {}

    Result<void> push(DataChunk chunk) override {
        step_.rows += chunk.selection.count();
        ++step_.chunks;
        const Tracer::Timer timer(&tracer_, next_step_);
        return next_.push(std::move(chunk));
    }
    [[nodiscard]] bool wants_more() const override { return next_.wants_more(); }

  private:
    Tracer& tracer_;
    StepTrace& step_;
    StepTrace* next_step_;
    Sink& next_;
};

} // namespace quarry::exec

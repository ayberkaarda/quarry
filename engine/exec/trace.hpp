#pragma once

#include "engine/bind/plan.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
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
    std::uint64_t rows_skipped = 0;   // of row groups that have no wanted row, for any reason
    std::uint64_t segments_read = 0;
    std::uint64_t segments_skipped = 0;
    std::uint64_t bytes_read = 0;
};

/// What a join, an aggregate or a sort has kept.
struct MemoryTrace {
    std::uint64_t peak = 0;               // bytes in memory
    std::uint64_t spilled = 0;            // bytes written to files
    std::uint64_t partitions = 0;         // of a join or an aggregate, or the runs of a sort
    std::uint64_t spilled_partitions = 0; // of these, and of their parts
};

/// What one step of a plan has done.
struct StepTrace {
    std::uint64_t rows = 0; // that it has given to the next step
    std::uint64_t chunks = 0;
    /// Without the steps before and after it. The times of all workers are added, so it can be
    /// more than the time of the query.
    std::chrono::nanoseconds time{};
    std::size_t workers = 0;           // the most in one of its pipelines
    std::optional<FileTrace> file;     // of a scan of a file
    std::optional<MemoryTrace> memory; // of a step that keeps rows
};

/// When a worker was busy with which morsels.
struct MorselSlice {
    std::size_t worker = 0;
    std::uint64_t first = 0; // counted from 0 in the pipeline
    std::uint64_t count = 0;
    std::chrono::nanoseconds begin{}; // since the query began
    std::chrono::nanoseconds end{};
};

struct PipelineTrace {
    /// The numbers of its steps, in the order in which a chunk goes through them. The last one
    /// keeps the rows, unless they are the result.
    std::vector<std::size_t> steps;
    std::uint64_t morsels = 0;
    std::size_t workers = 0;
    std::chrono::nanoseconds begin{};
    std::chrono::nanoseconds end{};
    /// Neighbours are put together if there are too many.
    std::vector<MorselSlice> slices;
};

/// What a whole query has done.
struct QueryTrace {
    std::vector<StepTrace> steps;
    std::vector<PipelineTrace> pipelines; // in the order in which they were at an end
    bool has_error = false;               // in rows that nobody needed
};

/// What one worker measures in one pipeline.
class WorkerTrace {
  public:
    explicit WorkerTrace(std::size_t steps) : steps_(steps) {}

    [[nodiscard]] StepTrace& step(std::size_t number) { return steps_[number]; }
    [[nodiscard]] const std::vector<StepTrace>& steps() const { return steps_; }
    [[nodiscard]] const std::vector<MorselSlice>& slices() const { return slices_; }
    void add_slice(const MorselSlice& slice);

    /// While it lives, the time belongs to a step, or to none. Then it belongs to the one before
    /// again. Does nothing without a trace.
    class Timer {
      public:
        Timer(WorkerTrace* trace, std::optional<std::size_t> step) : trace_(trace) {
            if (trace_ != nullptr)
                before_ = trace_->turn_to(step);
        }
        ~Timer() {
            if (trace_ != nullptr)
                trace_->turn_to(before_);
        }
        Timer(const Timer&) = delete;
        Timer(Timer&&) = delete;
        Timer& operator=(const Timer&) = delete;
        Timer& operator=(Timer&&) = delete;

      private:
        WorkerTrace* trace_;
        std::optional<std::size_t> before_;
    };

  private:
    std::optional<std::size_t> turn_to(std::optional<std::size_t> step);

    std::vector<StepTrace> steps_;
    std::vector<MorselSlice> slices_;
    std::uint64_t merged_ = 1; // morsels in a slice
    std::optional<std::size_t> current_;
    std::chrono::steady_clock::time_point since_;
};

/// Measures the steps of one plan while it runs.
class Tracer {
  public:
    explicit Tracer(const bind::Plan& plan);

    /// The place of a step in the order in which `describe` lists them.
    [[nodiscard]] std::size_t number(const bind::Plan& plan) const { return numbers_.at(&plan); }
    [[nodiscard]] WorkerTrace make_worker() const { return WorkerTrace(steps_.size()); }
    [[nodiscard]] std::chrono::nanoseconds now() const { return std::chrono::steady_clock::now() - begin_; }

    // These are for all threads.
    /// `failed`: it has an error, so it may not have looked at all the rows that it counts.
    void add(const WorkerTrace& worker, bool failed);
    void add(std::size_t step, const MemoryTrace& memory);
    void add(PipelineTrace pipeline);

    /// After the query.
    [[nodiscard]] QueryTrace take() { return {std::move(steps_), std::move(pipelines_), has_error_}; }

  private:
    void add_plan(const bind::Plan& plan);

    std::unordered_map<const bind::Plan*, std::size_t> numbers_;
    std::chrono::steady_clock::time_point begin_ = std::chrono::steady_clock::now();
    std::mutex mutex_; // for everything below
    std::vector<StepTrace> steps_;
    std::vector<PipelineTrace> pipelines_;
    bool has_error_ = false;
};

} // namespace quarry::exec

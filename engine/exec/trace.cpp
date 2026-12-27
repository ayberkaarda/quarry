#include "engine/exec/trace.hpp"

#include <algorithm>
#include <utility>

namespace quarry::exec {

namespace {

/// Slices of one worker in one pipeline, and pipelines of one query. A trace has to stay small
/// enough to be looked at.
constexpr std::size_t most_slices = 128;
constexpr std::size_t most_pipelines = 256;

} // namespace

void WorkerTrace::add_slice(const MorselSlice& slice) {
    if (!slices_.empty() && slices_.back().count < merged_) {
        slices_.back().count += slice.count;
        slices_.back().end = slice.end;
        return;
    }
    if (slices_.size() == most_slices) {
        merged_ *= 2;
        for (std::size_t index = 0; index < most_slices / 2; ++index) {
            MorselSlice both = slices_[index * 2];
            both.count += slices_[(index * 2) + 1].count;
            both.end = slices_[(index * 2) + 1].end;
            slices_[index] = both;
        }
        slices_.resize(most_slices / 2);
    }
    slices_.push_back(slice);
}

std::optional<std::size_t> WorkerTrace::turn_to(std::optional<std::size_t> step) {
    const auto now = std::chrono::steady_clock::now();
    if (current_)
        steps_[*current_].time += now - since_;
    since_ = now;
    return std::exchange(current_, step);
}

Tracer::Tracer(const bind::Plan& plan) {
    add_plan(plan);
    steps_.resize(numbers_.size());
}

// NOLINTNEXTLINE(misc-no-recursion)
void Tracer::add_plan(const bind::Plan& plan) {
    numbers_.emplace(&plan, numbers_.size());
    for (const bind::PlanPtr& input : plan.inputs)
        add_plan(*input);
}

void Tracer::add(const WorkerTrace& worker, bool failed) {
    const std::scoped_lock lock(mutex_);
    has_error_ = has_error_ || failed;
    for (std::size_t index = 0; index < steps_.size(); ++index) {
        StepTrace& into = steps_[index];
        const StepTrace& from = worker.steps()[index];
        into.rows += from.rows;
        into.chunks += from.chunks;
        into.time += from.time;
        if (const auto& file = from.file) {
            FileTrace& all = into.file ? *into.file : into.file.emplace();
            all.groups_read += file->groups_read;
            all.groups_skipped += file->groups_skipped;
            all.rows_skipped += file->rows_skipped;
            all.segments_read += file->segments_read;
            all.segments_skipped += file->segments_skipped;
            all.bytes_read += file->bytes_read;
        }
    }
}

void Tracer::add(std::size_t step, const MemoryTrace& memory) {
    const std::scoped_lock lock(mutex_);
    std::optional<MemoryTrace>& known = steps_[step].memory;
    MemoryTrace& all = known ? *known : known.emplace();
    all.peak = std::max(all.peak, memory.peak); // the parts of a step count together
    all.spilled += memory.spilled;
    all.partitions += memory.partitions;
    all.spilled_partitions += memory.spilled_partitions;
}

void Tracer::add(PipelineTrace pipeline) {
    const std::scoped_lock lock(mutex_);
    for (const std::size_t step : pipeline.steps)
        steps_[step].workers = std::max(steps_[step].workers, pipeline.workers);
    if (pipelines_.size() < most_pipelines)
        pipelines_.push_back(std::move(pipeline));
}

} // namespace quarry::exec

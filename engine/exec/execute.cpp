#include "engine/exec/execute.hpp"

#include "engine/exec/evaluate.hpp"
#include "engine/exec/file_scan.hpp"
#include "engine/exec/group_by.hpp"
#include "engine/exec/join.hpp"
#include "engine/exec/limit.hpp"
#include "engine/exec/sort.hpp"

#include <utility>

namespace quarry::exec {

namespace {

/// Counts what a step gives to the next one, and from there on the time belongs to that one.
class TraceStage : public PassingStage {
  public:
    TraceStage(std::size_t own, Stage& next) : PassingStage(next), own_(own) {}

    [[nodiscard]] Result<SinkPtr> open(Worker& worker) override {
        QUARRY_TRY(sink, next().open(worker));
        return std::make_unique<TraceSink>(*worker.trace(), own_, next().step(), std::move(sink));
    }
    [[nodiscard]] std::optional<std::size_t> step() const override { return own_; }
    void add_steps(std::vector<std::size_t>& steps) const override {
        steps.push_back(own_);
        next().add_steps(steps);
    }

  private:
    class TraceSink : public PassingSink {
      public:
        TraceSink(WorkerTrace& trace, std::size_t own, std::optional<std::size_t> after, SinkPtr next)
            : PassingSink(std::move(next)), trace_(trace), own_(own), after_(after) {}
        Result<void> push(DataChunk chunk) override {
            StepTrace& step = trace_.step(own_);
            step.rows += chunk.selection.count();
            ++step.chunks;
            const WorkerTrace::Timer timer(&trace_, after_);
            return next().push(std::move(chunk));
        }
        Result<void> end_morsel() override {
            const WorkerTrace::Timer timer(&trace_, after_);
            return next().end_morsel();
        }
        Result<void> finish() override {
            const WorkerTrace::Timer timer(&trace_, after_);
            return next().finish();
        }

      private:
        WorkerTrace& trace_;
        std::size_t own_;
        std::optional<std::size_t> after_;
    };

    std::size_t own_;
};

/// Only says that a step takes part in the pipeline.
class NamedStage : public PassingStage {
  public:
    NamedStage(std::size_t own, Stage& next) : PassingStage(next), own_(own) {}
    [[nodiscard]] Result<SinkPtr> open(Worker& worker) override { return next().open(worker); }
    [[nodiscard]] std::optional<std::size_t> step() const override { return next().step(); }
    void add_steps(std::vector<std::size_t>& steps) const override {
        steps.push_back(own_);
        next().add_steps(steps);
    }

  private:
    std::size_t own_;
};

/// A step that computes something of every chunk.
template <class Node, auto compute>
class ComputeStage : public PassingStage {
  public:
    ComputeStage(const Node& node, std::optional<std::size_t> own, Stage& next)
        : PassingStage(next), node_(node), own_(own) {}

    [[nodiscard]] Result<SinkPtr> open(Worker& worker) override {
        QUARRY_TRY(sink, next().open(worker));
        return std::make_unique<ComputeSink>(node_, std::move(sink));
    }
    [[nodiscard]] std::optional<std::size_t> step() const override { return own_; }

  private:
    class ComputeSink : public PassingSink {
      public:
        ComputeSink(const Node& node, SinkPtr next) : PassingSink(std::move(next)), node_(node) {}
        Result<void> push(DataChunk chunk) override {
            QUARRY_TRY(result, compute(node_, std::move(chunk)));
            return result.selection.empty() ? Result<void>() : next().push(std::move(result));
        }

      private:
        const Node& node_;
    };

    const Node& node_;
    std::optional<std::size_t> own_;
};

Result<DataChunk> filter(const bind::Filter& node, DataChunk chunk) {
    for (const bind::Expression& condition : node.conditions)
        QUARRY_ASSIGN(chunk.selection, select_rows(condition, chunk, chunk.selection));
    return chunk;
}
using FilterStage = ComputeStage<bind::Filter, filter>;

Result<DataChunk> project(const bind::Project& node, const DataChunk& chunk) {
    DataChunk result;
    result.size = chunk.size;
    result.selection = chunk.selection;
    result.columns.reserve(node.expressions.size());
    for (const bind::Expression& expression : node.expressions) {
        QUARRY_TRY(value, evaluate(expression, chunk, chunk.selection));
        result.columns.push_back(std::move(value));
    }
    return result;
}
using ProjectStage = ComputeStage<bind::Project, project>;

/// How many operators ask for memory, in the same way in which the executor goes through the plan.
// NOLINTNEXTLINE(misc-no-recursion)
std::size_t count_operators(const bind::Plan& plan, bool ordered, bool all_ordered) {
    std::size_t count = 0;
    bool inputs_ordered = ordered;
    bool right_ordered = false;
    if (const auto* aggregate = std::get_if<bind::Aggregate>(&plan.node)) {
        count = AggregateStage::operators(*aggregate);
        inputs_ordered = false;
    } else if (std::holds_alternative<bind::Sort>(plan.node)) {
        count = 1;
        inputs_ordered = true;
    } else if (std::holds_alternative<bind::Limit>(plan.node)) {
        inputs_ordered = true;
    } else if (const auto* join = std::get_if<bind::Join>(&plan.node)) {
        count = HashJoin::operators(ordered);
        right_ordered = HashJoin::orders_right(*join, ordered);
    }
    for (std::size_t index = 0; index < plan.inputs.size(); ++index) {
        const bool is_right = index == 1 && std::holds_alternative<bind::Join>(plan.node);
        count += count_operators(*plan.inputs[index],
                                 all_ordered || (is_right ? right_ordered : inputs_ordered), all_ordered);
    }
    return count;
}

class Executor {
  public:
    /// `all_ordered`: every step keeps the order of its rows, also if nobody sees it.
    Executor(const bind::Plan& plan, const ExecuteOptions& options, bool all_ordered)
        : execution_(options, count_operators(plan, true, all_ordered)), all_ordered_(all_ordered) {}

    /// Whether an error came from a step whose rows had no order, or from one above it. Then another
    /// one can come first the next time.
    [[nodiscard]] bool failed_without_order() const { return failed_without_order_; }

    /// Runs a step and everything below it. `ordered` says whether somebody sees the order of its
    /// rows. Each kind of step has its own function, so that deep plans need little of the stack.
    Result<void> run(const bind::Plan& plan, Stage& next, bool ordered) {
        return traced(plan, next, [&](Stage& stage) {
            return std::visit([&](const auto& node) { return run(node, plan, stage, ordered); }, plan.node);
        });
    }

  private:
    [[nodiscard]] std::optional<std::size_t> number(const bind::Plan& plan) const {
        const Tracer* const tracer = execution_.tracer();
        return tracer == nullptr ? std::nullopt : std::optional(tracer->number(plan));
    }

    /// Runs a step with a stage that counts, if somebody wants to know.
    template <class Run>
    Result<void> traced(const bind::Plan& plan, Stage& next, Run run) const {
        const auto step = number(plan);
        if (!step)
            return run(next);
        TraceStage stage(*step, next);
        return run(stage);
    }

    Result<void> run(const bind::OneRow& /*node*/, const bind::Plan& /*plan*/, Stage& next,
                     bool /*ordered*/) {
        ColumnSource source({}, 1, execution_.options());
        return execution_.run(source, next);
    }
    Result<void> run(const bind::Scan& scan, const bind::Plan& plan, Stage& next, bool /*ordered*/) {
        if (scan.table->stored) {
            FileSource source(scan, {}, execution_, number(plan), std::nullopt);
            return execution_.run(source, next);
        }
        std::vector<std::shared_ptr<const Column>> columns;
        columns.reserve(scan.columns.size());
        for (const std::size_t column : scan.columns)
            columns.push_back(scan.table->data[column]);
        ColumnSource source(std::move(columns), scan.table->rows, execution_.options());
        return execution_.run(source, next);
    }
    Result<void> run(const bind::Filter& filter, const bind::Plan& plan, Stage& next, bool ordered) {
        const bind::Plan& input = *plan.inputs[0];
        const auto* scan = std::get_if<bind::Scan>(&input.node);
        if (scan == nullptr || !scan->table->stored) {
            FilterStage stage(filter, number(plan), next);
            return run(input, stage, ordered);
        }
        FileSource source(*scan, filter.conditions, execution_, number(input), number(plan));
        const auto step = number(input);
        if (!step)
            return execution_.run(source, next);
        NamedStage stage(*step, next);
        return execution_.run(source, stage);
    }
    Result<void> run(const bind::Project& project, const bind::Plan& plan, Stage& next, bool ordered) {
        ProjectStage stage(project, number(plan), next);
        return run(*plan.inputs[0], stage, ordered);
    }
    Result<void> run(const bind::Limit& limit, const bind::Plan& plan, Stage& next, bool /*ordered*/) {
        RowsLeft left{limit.offset, limit.count};
        return run_limited(*plan.inputs[0], left, next);
    }
    Result<void> run(const bind::Aggregate& aggregate, const bind::Plan& plan, Stage& next, bool ordered) {
        AggregateStage stage(execution_, aggregate, number(plan));
        QUARRY_CHECK(run(*plan.inputs[0], stage, all_ordered_));
        return note(stage.finish(next, ordered), ordered);
    }
    Result<void> run(const bind::Sort& sort, const bind::Plan& plan, Stage& next, bool /*ordered*/) {
        std::vector<SortColumn> columns;
        columns.reserve(sort.keys.size());
        for (const bind::SortKey& key : sort.keys)
            columns.push_back({key.column, key.descending, key.nulls_first});
        SortStage stage(execution_, "ORDER BY", std::move(columns), types_of(plan.columns), sort.most,
                        number(plan));
        // Rows that are equal keep their order.
        QUARRY_CHECK(run(*plan.inputs[0], stage, true));
        return stage.finish(next);
    }
    Result<void> run(const bind::Join& /*node*/, const bind::Plan& plan, Stage& next, bool ordered) {
        HashJoin join(execution_, plan, number(plan), ordered);
        const bool right_ordered = join.right_is_ordered() || all_ordered_;
        QUARRY_CHECK(run(*plan.inputs[1], join.right(), right_ordered));
        QUARRY_TRY_CONST(left, join.left(next));
        const auto done = note(run(*plan.inputs[0], *left, ordered), ordered);
        if (!done) {
            // Which key was the first one depends on the order of the right side, whatever the left one has.
            return note(done, right_ordered || !join.right_key_failed());
        }
        return note(join.finish(), ordered);
    }
    Result<void> note(Result<void> done, bool ordered) {
        failed_without_order_ = failed_without_order_ || (!done && !ordered);
        return done;
    }
    Result<void> run(const bind::UnionAll& /*node*/, const bind::Plan& plan, Stage& next, bool ordered) {
        for (const bind::PlanPtr& part : plan.inputs) {
            if (!next.wants_more())
                break;
            QUARRY_CHECK(run(*part, next, ordered));
        }
        return {};
    }

    /// LIMIT goes below projections and into the parts of a UNION ALL, so that
    /// expressions are computed only for rows of the result. Otherwise the size of a
    /// chunk could decide whether a row after the last one causes an error.
    Result<void> run_limited(const bind::Plan& plan, RowsLeft& left, Stage& next) {
        if (left.is_used_up())
            return {};
        if (const auto* project = std::get_if<bind::Project>(&plan.node)) {
            return traced(plan, next, [&](Stage& stage) {
                ProjectStage last(*project, number(plan), stage);
                return run_limited(*plan.inputs[0], left, last);
            });
        }
        if (std::holds_alternative<bind::UnionAll>(plan.node)) {
            return traced(plan, next, [&](Stage& stage) -> Result<void> {
                for (const bind::PlanPtr& part : plan.inputs) {
                    if (!stage.wants_more())
                        break;
                    QUARRY_CHECK(run_limited(*part, left, stage));
                }
                return {};
            });
        }
        LimitStage stage(execution_, left, next);
        QUARRY_CHECK(run(plan, stage, true));
        return stage.finish();
    }

    Execution execution_;
    bool all_ordered_;
    bool failed_without_order_ = false;
};

/// Forgets all rows.
class NoStage : public Stage {
  public:
    [[nodiscard]] Result<SinkPtr> open(Worker& /*worker*/) override { return std::make_unique<NoSink>(); }

  private:
    class NoSink : public Sink {
        Result<void> push(DataChunk /*chunk*/) override { return {}; }
    };
};

/// Whether it is about the values of rows, and not about the system or the wish of the user.
bool is_about_rows(const Error& error) {
    switch (error.code) {
    case ErrorCode::memory:
    case ErrorCode::cancelled:
    case ErrorCode::file:
    case ErrorCode::damaged:
    case ErrorCode::limit:
        return false;
    default:
        return true;
    }
}

} // namespace

std::vector<Type> types_of(const std::vector<bind::PlanColumn>& columns) {
    std::vector<Type> types;
    types.reserve(columns.size());
    for (const bind::PlanColumn& column : columns)
        types.push_back(column.type);
    return types;
}

Result<void> execute(const bind::Plan& plan, const ExecuteOptions& options, Stage& stage) {
    // Its budget is about the memory of the system, so what an earlier query has left has to be free.
    const bool keeps_rows = options.workers != nullptr && count_operators(plan, true, false) > 0;
    if (keeps_rows)
        QUARRY_CHECK(options.workers->wait_for_discarded(options.cancel));
    Result<void> done;
    {
        Executor executor(plan, options, false);
        done = executor.run(plan, stage, true);
        if (done || !executor.failed_without_order() || !is_about_rows(done.error()))
            return done;
    }
    // Which error came first was a matter of luck. With an order of all rows it is always the same one,
    // so the query looks for it again.
    if (keeps_rows)
        QUARRY_CHECK(options.workers->wait_for_discarded(options.cancel));
    ExecuteOptions again = options;
    again.tracer = nullptr;
    NoStage nowhere;
    auto same = Executor(plan, again, true).run(plan, nowhere, true);
    if (same || (!is_about_rows(same.error()) && same.error().code != ErrorCode::cancelled))
        return done;
    return same;
}

} // namespace quarry::exec

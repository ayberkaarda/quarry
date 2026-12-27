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
std::size_t count_operators(const bind::Plan& plan, bool ordered) {
    std::size_t count = 0;
    bool inputs_ordered = ordered;
    if (const auto* aggregate = std::get_if<bind::Aggregate>(&plan.node)) {
        count = AggregateStage::operators(*aggregate);
        inputs_ordered = false;
    } else if (std::holds_alternative<bind::Sort>(plan.node)) {
        count = 1;
        inputs_ordered = true;
    } else if (std::holds_alternative<bind::Limit>(plan.node)) {
        inputs_ordered = true;
    } else if (std::holds_alternative<bind::Join>(plan.node)) {
        count = HashJoin::operators(ordered);
    }
    for (const bind::PlanPtr& input : plan.inputs)
        count += count_operators(*input, inputs_ordered);
    return count;
}

class Executor {
  public:
    Executor(const bind::Plan& plan, const ExecuteOptions& options)
        : execution_(options, count_operators(plan, true)) {}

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
        QUARRY_CHECK(run(*plan.inputs[0], stage, false));
        return stage.finish(next, ordered);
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
        QUARRY_CHECK(run(*plan.inputs[1], join.right(), join.right_is_ordered()));
        QUARRY_TRY_CONST(left, join.left(next));
        QUARRY_CHECK(run(*plan.inputs[0], *left, ordered));
        return join.finish();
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
};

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
    if (options.workers != nullptr && count_operators(plan, true) > 0)
        QUARRY_CHECK(options.workers->wait_for_discarded(options.cancel));
    return Executor(plan, options).run(plan, stage, true);
}

} // namespace quarry::exec

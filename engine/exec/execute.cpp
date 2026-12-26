#include "engine/exec/execute.hpp"

#include "engine/exec/aggregates.hpp"
#include "engine/exec/evaluate.hpp"
#include "engine/exec/file_scan.hpp"
#include "engine/exec/join.hpp"
#include "engine/exec/row_table.hpp"
#include "engine/exec/trace.hpp"

#include <algorithm>
#include <numeric>
#include <utility>

namespace quarry::exec {

namespace {

using ColumnPtr = std::shared_ptr<const Column>;

class FilterSink : public Sink {
  public:
    FilterSink(const bind::Filter& node, Sink& next) : node_(node), next_(next) {}

    Result<void> push(DataChunk chunk) override {
        for (const bind::Expression& condition : node_.conditions)
            QUARRY_ASSIGN(chunk.selection, select_rows(condition, chunk, chunk.selection));
        if (chunk.selection.empty())
            return {};
        return next_.push(std::move(chunk));
    }
    [[nodiscard]] bool wants_more() const override { return next_.wants_more(); }

  private:
    const bind::Filter& node_;
    Sink& next_;
};

class ProjectSink : public Sink {
  public:
    ProjectSink(const bind::Project& node, Sink& next) : node_(node), next_(next) {}

    Result<void> push(DataChunk chunk) override {
        DataChunk result;
        result.size = chunk.size;
        result.selection = chunk.selection;
        result.columns.reserve(node_.expressions.size());
        for (const bind::Expression& expression : node_.expressions) {
            QUARRY_TRY(value, evaluate(expression, chunk, chunk.selection));
            result.columns.push_back(std::move(value));
        }
        return next_.push(std::move(result));
    }
    [[nodiscard]] bool wants_more() const override { return next_.wants_more(); }

  private:
    const bind::Project& node_;
    Sink& next_;
};

/// The rows that a LIMIT still has to skip and to give. The parts of a UNION ALL share it.
struct RowBudget {
    std::uint64_t skip;
    std::optional<std::uint64_t> left; // empty: all rows

    [[nodiscard]] bool used_up() const { return left && *left == 0; }
};

class LimitSink : public Sink {
  public:
    LimitSink(RowBudget& budget, Sink& next) : budget_(budget), next_(next) {}

    Result<void> push(DataChunk chunk) override {
        const std::size_t count = chunk.selection.count();
        const auto skipped = static_cast<std::size_t>(std::min<std::uint64_t>(budget_.skip, count));
        budget_.skip -= skipped;
        std::size_t taken = count - skipped;
        if (budget_.left) {
            taken = static_cast<std::size_t>(std::min<std::uint64_t>(taken, *budget_.left));
            *budget_.left -= taken;
        }
        if (taken == 0)
            return {};
        chunk.selection = chunk.selection.part(skipped, taken);
        return next_.push(std::move(chunk));
    }
    [[nodiscard]] bool wants_more() const override { return !budget_.used_up() && next_.wants_more(); }

  private:
    RowBudget& budget_;
    Sink& next_;
};

/// Pushes columns of equal length in chunks, until the sink has enough.
Result<void> emit(const std::vector<ColumnPtr>& columns, std::size_t rows, const ExecuteOptions& options,
                  Sink& sink) {
    for (std::size_t begin = 0; begin < rows && sink.wants_more(); begin += options.vector_size) {
        DataChunk chunk;
        chunk.size = std::min(options.vector_size, rows - begin);
        chunk.selection = SelectionVector::all(chunk.size);
        chunk.columns.reserve(columns.size());
        for (const ColumnPtr& column : columns)
            chunk.columns.push_back(Column::slice(column, begin, chunk.size));
        QUARRY_CHECK(sink.push(std::move(chunk)));
    }
    return {};
}

class AggregateSink : public Sink {
  public:
    explicit AggregateSink(const bind::Aggregate& node) : node_(node), table_(types(node)) {
        for (const bind::AggregateCall& call : node.calls)
            aggregators_.push_back(make_aggregator(call, call.argument ? call.argument->type : Type{}));
        // Without GROUP BY there is one group, even without a row.
        if (node.groups.empty())
            resize(1);
    }

    Result<void> push(DataChunk chunk) override {
        const SelectionVector& selection = chunk.selection;
        if (selection.empty())
            return {};
        std::vector<std::uint32_t> groups(selection.count());
        if (!node_.groups.empty()) {
            std::vector<Vector> keys;
            keys.reserve(node_.groups.size());
            for (const bind::Expression& group : node_.groups) {
                QUARRY_TRY(key, evaluate(group, chunk, selection));
                keys.push_back(std::move(key));
            }
            QUARRY_CHECK(check_rows(table_.size() + selection.count()));
            table_.find_or_add(keys, selection, groups);
            resize(table_.size());
        }
        for (std::size_t index = 0; index < aggregators_.size(); ++index) {
            Vector input;
            if (const auto& argument = node_.calls[index].argument) {
                QUARRY_ASSIGN(input, evaluate(*argument, chunk, selection));
            }
            QUARRY_CHECK(aggregators_[index]->update(groups, input, selection));
        }
        return {};
    }
    [[nodiscard]] bool wants_more() const override { return true; }

    Result<void> finish(const ExecuteOptions& options, Sink& sink) {
        std::vector<ColumnPtr> columns(table_.columns().begin(), table_.columns().end());
        for (const auto& aggregator : aggregators_) {
            QUARRY_TRY(column, aggregator->finish());
            columns.push_back(std::move(column));
        }
        return emit(columns, node_.groups.empty() ? 1 : table_.size(), options, sink);
    }

  private:
    static std::vector<Type> types(const bind::Aggregate& node) {
        std::vector<Type> result;
        result.reserve(node.groups.size());
        for (const bind::Expression& group : node.groups)
            result.push_back(group.type);
        return result;
    }
    void resize(std::size_t groups) {
        for (const auto& aggregator : aggregators_)
            aggregator->resize(groups);
    }

    const bind::Aggregate& node_;
    RowTable table_;
    std::vector<std::unique_ptr<Aggregator>> aggregators_;
};

class SortSink : public Sink {
  public:
    SortSink(const bind::Sort& node, std::vector<Type> types)
        : node_(node), types_(std::move(types)), rows_(types_) {}

    Result<void> push(DataChunk chunk) override {
        QUARRY_CHECK(check_rows(rows_.rows() + chunk.selection.count()));
        rows_.append(chunk);
        // Sorting now and then costs little for each row, and memory stays small.
        static constexpr std::uint64_t spare = 8'192;
        if (node_.most && rows_.rows() / 2 > std::max(*node_.most, spare))
            keep_best();
        return {};
    }
    [[nodiscard]] bool wants_more() const override { return true; }

    Result<void> finish(const ExecuteOptions& options, Sink& sink) {
        const std::vector<std::uint32_t> order = sorted();
        for (std::size_t begin = 0; begin < order.size() && sink.wants_more(); begin += options.vector_size) {
            DataChunk chunk;
            chunk.size = std::min(options.vector_size, order.size() - begin);
            chunk.selection = SelectionVector::all(chunk.size);
            const std::span<const std::uint32_t> rows = std::span(order).subspan(begin, chunk.size);
            for (const ColumnPtr& column : rows_.columns())
                chunk.columns.push_back(Column::gather(column, rows));
            QUARRY_CHECK(sink.push(std::move(chunk)));
        }
        return {};
    }

  private:
    /// The rows in order, but not more than are needed.
    [[nodiscard]] std::vector<std::uint32_t> sorted() const {
        std::vector<std::uint32_t> order(rows_.rows());
        std::iota(order.begin(), order.end(), 0U);
        std::ranges::stable_sort(order, [&](std::uint32_t a, std::uint32_t b) { return before(a, b); });
        if (node_.most && *node_.most < order.size())
            order.resize(static_cast<std::size_t>(*node_.most));
        return order;
    }

    /// Rows that are equal stay in their order, because later rows come after these.
    void keep_best() {
        const std::vector<std::uint32_t> order = sorted();
        DataChunk best;
        best.size = order.size();
        best.selection = SelectionVector::all(best.size);
        for (const ColumnPtr& column : rows_.columns())
            best.columns.push_back(Column::gather(column, order));
        rows_ = RowStore(types_);
        rows_.append(best);
    }

    [[nodiscard]] bool before(std::uint32_t a, std::uint32_t b) const {
        for (const bind::SortKey& key : node_.keys) {
            const Column& column = *rows_.columns()[key.column];
            const bool a_valid = column.is_valid(a);
            const bool b_valid = column.is_valid(b);
            if (!a_valid || !b_valid) {
                if (a_valid == b_valid)
                    continue;
                return a_valid != key.nulls_first;
            }
            const std::weak_ordering order = column.order_of(a, b);
            if (order == 0)
                continue;
            return key.descending ? order > 0 : order < 0;
        }
        return false;
    }

    const bind::Sort& node_;
    std::vector<Type> types_;
    RowStore rows_;
};

class Executor {
  public:
    explicit Executor(const ExecuteOptions& options) : options_(options) {}

    /// Each kind of step has its own function, so that deep plans need little of the stack.
    Result<void> run(const bind::Plan& plan, Sink& next) const {
        return traced(plan, next, [&](Sink& sink) {
            return std::visit([&](const auto& node) { return run(node, plan, sink); }, plan.node);
        });
    }

  private:
    /// Runs a step with a sink that counts, if somebody wants to know.
    template <class Run>
    Result<void> traced(const bind::Plan& plan, Sink& next, Run run) const {
        if (options_.tracer == nullptr)
            return run(next);
        StepTrace& step = options_.tracer->step(plan);
        const Tracer::Timer timer(options_.tracer, &step);
        TraceSink sink(*options_.tracer, step, timer.before(), next);
        return run(sink);
    }

    static Result<void> run(const bind::OneRow& /*node*/, const bind::Plan& /*plan*/, Sink& next) {
        DataChunk chunk;
        chunk.size = 1;
        chunk.selection = SelectionVector::all(1);
        return next.push(std::move(chunk));
    }
    Result<void> run(const bind::Scan& scan, const bind::Plan& plan, Sink& next) const {
        if (scan.table->stored)
            return scan_file(plan, {}, options_, next);
        std::vector<ColumnPtr> columns;
        columns.reserve(scan.columns.size());
        for (const std::size_t column : scan.columns)
            columns.push_back(scan.table->data[column]);
        return emit(columns, scan.table->rows, options_, next);
    }
    Result<void> run(const bind::Filter& filter, const bind::Plan& plan, Sink& next) const {
        const auto* scan = std::get_if<bind::Scan>(&plan.inputs[0]->node);
        if (scan != nullptr && scan->table->stored)
            return scan_file(*plan.inputs[0], filter.conditions, options_, next);
        FilterSink step(filter, next);
        return run(*plan.inputs[0], step);
    }
    Result<void> run(const bind::Project& project, const bind::Plan& plan, Sink& next) const {
        ProjectSink step(project, next);
        return run(*plan.inputs[0], step);
    }
    Result<void> run(const bind::Limit& limit, const bind::Plan& plan, Sink& next) const {
        RowBudget budget{limit.offset, limit.count};
        return run_limited(*plan.inputs[0], budget, next);
    }
    Result<void> run(const bind::Aggregate& aggregate, const bind::Plan& plan, Sink& next) const {
        AggregateSink step(aggregate);
        QUARRY_CHECK(run(*plan.inputs[0], step));
        return step.finish(options_, next);
    }
    Result<void> run(const bind::Sort& sort, const bind::Plan& plan, Sink& next) const {
        SortSink step(sort, types_of(plan.columns));
        QUARRY_CHECK(run(*plan.inputs[0], step));
        return step.finish(options_, next);
    }
    Result<void> run(const bind::Join& /*node*/, const bind::Plan& plan, Sink& next) const {
        JoinTable table(plan);
        QUARRY_CHECK(run(*plan.inputs[1], table));
        table.finish();
        JoinProbe step(plan, table, options_, next);
        QUARRY_CHECK(run(*plan.inputs[0], step));
        return step.finish();
    }
    Result<void> run(const bind::UnionAll& /*node*/, const bind::Plan& plan, Sink& next) const {
        for (const bind::PlanPtr& part : plan.inputs) {
            if (!next.wants_more())
                break;
            QUARRY_CHECK(run(*part, next));
        }
        return {};
    }

    /// LIMIT goes below projections and into the parts of a UNION ALL, so that
    /// expressions are computed only for rows of the result. Otherwise the size of a
    /// chunk could decide whether a row after the last one causes an error.
    Result<void> run_limited(const bind::Plan& plan, RowBudget& budget, Sink& next) const {
        if (budget.used_up())
            return {};
        if (const auto* project = std::get_if<bind::Project>(&plan.node)) {
            return traced(plan, next, [&](Sink& sink) {
                ProjectSink last(*project, sink);
                return run_limited(*plan.inputs[0], budget, last);
            });
        }
        if (std::holds_alternative<bind::UnionAll>(plan.node)) {
            return traced(plan, next, [&](Sink& sink) -> Result<void> {
                for (const bind::PlanPtr& part : plan.inputs) {
                    if (!sink.wants_more())
                        break;
                    QUARRY_CHECK(run_limited(*part, budget, sink));
                }
                return {};
            });
        }
        LimitSink step(budget, next);
        return run(plan, step);
    }

    const ExecuteOptions& options_;
};

} // namespace

std::vector<Type> types_of(const std::vector<bind::PlanColumn>& columns) {
    std::vector<Type> types;
    types.reserve(columns.size());
    for (const bind::PlanColumn& column : columns)
        types.push_back(column.type);
    return types;
}

Result<void> check_rows(std::size_t rows) {
    // Rows are numbered with 32 bits.
    if (rows < UINT32_MAX)
        return {};
    return fail(ErrorCode::limit, "one step of the query has more than 4,294,967,294 rows");
}

Result<void> execute(const bind::Plan& plan, const ExecuteOptions& options, Sink& sink) {
    return Executor(options).run(plan, sink);
}

} // namespace quarry::exec

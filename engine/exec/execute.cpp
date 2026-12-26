#include "engine/exec/execute.hpp"

#include "engine/exec/aggregates.hpp"
#include "engine/exec/evaluate.hpp"
#include "engine/exec/join.hpp"
#include "engine/exec/row_table.hpp"

#include <algorithm>
#include <numeric>
#include <utility>

namespace quarry::exec {

namespace {

using ColumnPtr = std::shared_ptr<const Column>;

class FilterSink : public Sink {
  public:
    FilterSink(const bind::Filter& node, Sink& next) : node_(node), next_(next) {}

    Result<bool> push(DataChunk chunk) override {
        for (const bind::Expression& condition : node_.conditions)
            QUARRY_ASSIGN(chunk.selection, select_rows(condition, chunk, chunk.selection));
        if (chunk.selection.empty())
            return true;
        return next_.push(std::move(chunk));
    }

  private:
    const bind::Filter& node_;
    Sink& next_;
};

class ProjectSink : public Sink {
  public:
    ProjectSink(const bind::Project& node, Sink& next) : node_(node), next_(next) {}

    Result<bool> push(DataChunk chunk) override {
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

    Result<bool> push(DataChunk chunk) override {
        const std::size_t count = chunk.selection.count();
        const auto skipped = static_cast<std::size_t>(std::min<std::uint64_t>(budget_.skip, count));
        budget_.skip -= skipped;
        std::size_t taken = count - skipped;
        if (budget_.left) {
            taken = static_cast<std::size_t>(std::min<std::uint64_t>(taken, *budget_.left));
            *budget_.left -= taken;
        }
        if (taken > 0) {
            chunk.selection = chunk.selection.part(skipped, taken);
            QUARRY_TRY_CONST(more, next_.push(std::move(chunk)));
            if (!more)
                return false;
        }
        return !budget_.used_up();
    }

  private:
    RowBudget& budget_;
    Sink& next_;
};

/// Pushes columns of equal length in chunks.
Result<bool> emit(const std::vector<ColumnPtr>& columns, std::size_t rows, const ExecuteOptions& options,
                  Sink& sink) {
    for (std::size_t begin = 0; begin < rows; begin += options.vector_size) {
        DataChunk chunk;
        chunk.size = std::min(options.vector_size, rows - begin);
        chunk.selection = SelectionVector::all(chunk.size);
        chunk.columns.reserve(columns.size());
        for (const ColumnPtr& column : columns)
            chunk.columns.push_back(Column::slice(column, begin, chunk.size));
        QUARRY_TRY_CONST(more, sink.push(std::move(chunk)));
        if (!more)
            return false;
    }
    return true;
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

    Result<bool> push(DataChunk chunk) override {
        const SelectionVector& selection = chunk.selection;
        if (selection.empty())
            return true;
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
        return true;
    }

    Result<bool> finish(const ExecuteOptions& options, Sink& sink) {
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
    SortSink(const bind::Sort& node, const std::vector<bind::PlanColumn>& columns) : node_(node) {
        types_.reserve(columns.size());
        for (const bind::PlanColumn& column : columns)
            types_.push_back(column.type);
        clear();
    }

    Result<bool> push(DataChunk chunk) override {
        rows_ += chunk.selection.count();
        QUARRY_CHECK(check_rows(rows_));
        for (std::size_t index = 0; index < columns_.size(); ++index) {
            columns_[index]->append(chunk.columns[index], chunk.selection);
        }
        // Sorting now and then costs little for each row, and memory stays small.
        static constexpr std::uint64_t spare = 8'192;
        if (node_.most && rows_ / 2 > std::max(*node_.most, spare))
            keep_best();
        return true;
    }

    Result<bool> finish(const ExecuteOptions& options, Sink& sink) {
        const std::vector<std::uint32_t> order = sorted();
        for (std::size_t begin = 0; begin < order.size(); begin += options.vector_size) {
            DataChunk chunk;
            chunk.size = std::min(options.vector_size, order.size() - begin);
            chunk.selection = SelectionVector::all(chunk.size);
            const std::span<const std::uint32_t> rows = std::span(order).subspan(begin, chunk.size);
            for (const auto& column : columns_)
                chunk.columns.push_back(Column::gather(column, rows));
            QUARRY_TRY_CONST(more, sink.push(std::move(chunk)));
            if (!more)
                return false;
        }
        return true;
    }

  private:
    void clear() {
        columns_.clear();
        for (const Type& type : types_)
            columns_.push_back(std::make_shared<Column>(type));
        rows_ = 0;
    }

    /// The rows in order, but not more than are needed.
    [[nodiscard]] std::vector<std::uint32_t> sorted() const {
        std::vector<std::uint32_t> order(rows_);
        std::iota(order.begin(), order.end(), 0U);
        std::ranges::stable_sort(order, [&](std::uint32_t a, std::uint32_t b) { return before(a, b); });
        if (node_.most && *node_.most < order.size())
            order.resize(static_cast<std::size_t>(*node_.most));
        return order;
    }

    /// Rows that are equal stay in their order, because later rows come after these.
    void keep_best() {
        const std::vector<std::uint32_t> order = sorted();
        const std::vector<std::shared_ptr<Column>> old = columns_;
        clear();
        rows_ = order.size();
        for (std::size_t index = 0; index < old.size(); ++index)
            columns_[index]->append(Column::gather(old[index], order), SelectionVector::all(order.size()));
    }

    [[nodiscard]] bool before(std::uint32_t a, std::uint32_t b) const {
        for (const bind::SortKey& key : node_.keys) {
            const Column& column = *columns_[key.column];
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
    std::vector<std::shared_ptr<Column>> columns_;
    std::size_t rows_ = 0;
};

struct Executor {
    const ExecuteOptions& options;

    Result<bool> run(const bind::Plan& plan, Sink& next) const {
        const auto input = [&](Sink& step) { return run(*plan.inputs[0], step); };
        if (std::holds_alternative<bind::OneRow>(plan.node)) {
            DataChunk chunk;
            chunk.size = 1;
            chunk.selection = SelectionVector::all(1);
            return next.push(std::move(chunk));
        }
        if (const auto* scan = std::get_if<bind::Scan>(&plan.node)) {
            std::vector<ColumnPtr> columns;
            columns.reserve(scan->columns.size());
            for (const std::size_t column : scan->columns)
                columns.push_back(scan->table->data[column]);
            return emit(columns, scan->table->rows, options, next);
        }
        if (const auto* filter = std::get_if<bind::Filter>(&plan.node)) {
            FilterSink step(*filter, next);
            return input(step);
        }
        if (const auto* project = std::get_if<bind::Project>(&plan.node)) {
            ProjectSink step(*project, next);
            return input(step);
        }
        if (const auto* limit = std::get_if<bind::Limit>(&plan.node)) {
            RowBudget budget{limit->offset, limit->count};
            return run_limited(*plan.inputs[0], budget, next);
        }
        if (const auto* aggregate = std::get_if<bind::Aggregate>(&plan.node)) {
            AggregateSink step(*aggregate);
            QUARRY_CHECK(input(step));
            return step.finish(options, next);
        }
        if (const auto* sort = std::get_if<bind::Sort>(&plan.node)) {
            SortSink step(*sort, plan.columns);
            QUARRY_CHECK(input(step));
            return step.finish(options, next);
        }
        if (std::holds_alternative<bind::Join>(plan.node)) {
            JoinTable table(plan);
            QUARRY_CHECK(run(*plan.inputs[1], table));
            table.finish();
            JoinProbe step(plan, table, options, next);
            QUARRY_TRY_CONST(more, input(step));
            return more ? step.finish() : Result<bool>(false);
        }
        for (const bind::PlanPtr& part : plan.inputs) {
            QUARRY_TRY_CONST(more, run(*part, next));
            if (!more)
                return false;
        }
        return true;
    }

    /// LIMIT goes below projections and into the parts of a UNION ALL, so that
    /// expressions are computed only for rows of the result. Otherwise the size of a
    /// chunk could decide whether a row after the last one causes an error.
    Result<bool> run_limited(const bind::Plan& plan, RowBudget& budget, Sink& next) const {
        if (budget.used_up())
            return true;
        if (const auto* project = std::get_if<bind::Project>(&plan.node)) {
            ProjectSink last(*project, next);
            return run_limited(*plan.inputs[0], budget, last);
        }
        if (std::holds_alternative<bind::UnionAll>(plan.node)) {
            for (const bind::PlanPtr& part : plan.inputs) {
                QUARRY_TRY_CONST(more, run_limited(*part, budget, next));
                if (!more)
                    return false;
            }
            return true;
        }
        LimitSink step(budget, next);
        return run(plan, step);
    }
};

} // namespace

Result<void> check_rows(std::size_t rows) {
    // Rows are numbered with 32 bits.
    if (rows < UINT32_MAX)
        return {};
    return fail(ErrorCode::limit, "one step of the query has more than 4,294,967,294 rows");
}

Result<bool> execute(const bind::Plan& plan, const ExecuteOptions& options, Sink& sink) {
    return Executor{options}.run(plan, sink);
}

} // namespace quarry::exec

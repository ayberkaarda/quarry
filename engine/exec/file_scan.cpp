#include "engine/exec/file_scan.hpp"

#include "engine/exec/evaluate.hpp"
#include "engine/exec/trace.hpp"
#include "engine/exec/zones.hpp"
#include "engine/opt/failure.hpp"
#include "engine/storage/table_file.hpp"

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>

namespace quarry::exec {

namespace {

using bind::Expression;
using bind::Operation;

struct Condition {
    Expression expression;
    std::vector<std::size_t> columns; // that it needs, each once
    bool safe = false;                // neither this one nor one in front of it can fail
    bool alone_safe = false;          // this one cannot fail
};

/// Computes the parts without a column once. A part that fails stays as it is, because
/// perhaps no row needs it. Returns whether the expression is a constant now.
// NOLINTNEXTLINE(misc-no-recursion)
bool fold(Expression& expression) {
    if (expression.operation == Operation::constant)
        return true;
    if (expression.operation == Operation::column)
        return false;
    bool constant = !expression.arguments.empty();
    for (Expression& argument : expression.arguments)
        constant = fold(argument) && constant;
    if (!constant)
        return false;
    DataChunk one;
    one.size = 1;
    one.selection = SelectionVector::all(1);
    auto value = evaluate(expression, one, one.selection);
    if (!value)
        return false;
    value->set_constant();
    expression = bind::make_constant(std::move(*value), expression.where);
    return true;
}

/// a AND b as two conditions: the second one only sees what the first one leaves.
// NOLINTNEXTLINE(misc-no-recursion)
void split(const Expression& expression, std::vector<Condition>& into) {
    if (expression.operation == Operation::logical_and) {
        for (const Expression& argument : expression.arguments)
            split(argument, into);
        return;
    }
    Condition condition{.expression = expression, .columns = {}};
    fold(condition.expression);
    bind::for_each_column(std::as_const(condition.expression), [&](const Expression& column) {
        if (!std::ranges::contains(condition.columns, column.index))
            condition.columns.push_back(column.index);
    });
    condition.alone_safe = !opt::can_fail(condition.expression);
    condition.safe = condition.alone_safe && (into.empty() || into.back().safe);
    into.push_back(std::move(condition));
}

/// For which entries of a segment a condition is true.
struct Answers {
    std::vector<std::uint8_t> entries;
    bool null = false; // the answer for a row that is null
    bool any = false;
};

class FileScan {
  public:
    FileScan(const bind::Plan& plan, const std::vector<Expression>& conditions, const ExecuteOptions& options,
             Sink& next)
        : scan_(std::get<bind::Scan>(plan.node)), table_(*scan_.table->stored), options_(options),
          next_(next), step_(options.tracer == nullptr ? nullptr : &options.tracer->step(plan)),
          counts_rows_(!conditions.empty()), values_(scan_.columns.size()) {
        for (const Expression& condition : conditions)
            split(condition, conditions_);
        if (step_ != nullptr)
            file_trace_ = &step_->file.emplace();
    }

    Result<void> run() {
        for (std::size_t group = 0; group < table_.groups() && next_.wants_more(); ++group)
            QUARRY_CHECK(run_group(group));
        return {};
    }

  private:
    struct Task {
        const Condition* condition;
        std::optional<Answers> answers;
    };

    Result<void> run_group(std::size_t group) {
        group_ = group;
        rows_ = std::min(storage::group_rows, table_.rows - group * storage::group_rows);
        for (auto& values : values_)
            values.reset();
        std::vector<Task> tasks;
        if (!look_at_zones(tasks)) {
            count([](FileTrace& trace) { ++trace.groups_skipped; });
            skip_the_rest();
            return {};
        }
        count([](FileTrace& trace) { ++trace.groups_read; });
        for (Task& task : tasks) {
            QUARRY_CHECK(answer(task));
            if (task.condition->safe && task.answers && !task.answers->any) {
                skip_the_rest();
                return {};
            }
        }
        // Answers for codes are cheaper than anything else, and may go first where nothing can fail.
        const auto safe_end =
            std::ranges::find_if(tasks, [](const Task& task) { return !task.condition->safe; });
        std::ranges::stable_partition(tasks.begin(), safe_end,
                                      [](const Task& task) { return task.answers.has_value(); });
        for (std::size_t begin = 0; begin < rows_; begin += options_.vector_size) {
            if (!next_.wants_more())
                return {};
            QUARRY_CHECK(run_chunk(tasks, begin));
        }
        skip_the_rest();
        return {};
    }

    /// False if no row can be true. Conditions that are true for all rows are left out.
    bool look_at_zones(std::vector<Task>& tasks) const {
        std::optional<Zone> zone;
        for (const Condition& condition : conditions_) {
            if (condition.alone_safe) {
                if (!zone)
                    zone = zone_of_group();
                const Outcomes possible = outcomes(condition.expression, *zone);
                if (!possible.yes && condition.safe)
                    return false;
                if (!possible.no && !possible.unknown)
                    continue;
            }
            tasks.push_back({&condition, std::nullopt});
        }
        return true;
    }

    [[nodiscard]] Zone zone_of_group() const {
        Zone zone;
        zone.smallest.size = zone.largest.size = 1;
        zone.smallest.selection = zone.largest.selection = SelectionVector::all(1);
        for (const std::size_t column : scan_.columns) {
            const storage::StoredColumn& data = table_.data[column];
            zone.smallest.columns.push_back(Column::slice(data.smallest, group_, 1));
            zone.largest.columns.push_back(Column::slice(data.largest, group_, 1));
            zone.has_null.push_back(data.segments[group_].nulls > 0);
        }
        return zone;
    }

    Result<void> load(std::size_t column) {
        if (values_[column])
            return {};
        const Tracer::Timer timer(options_.tracer, step_);
        QUARRY_TRY(values, table_.read_segment(scan_.columns[column], group_));
        values_[column] = std::make_unique<const storage::SegmentValues>(std::move(values));
        const std::uint64_t bytes = table_.data[scan_.columns[column]].segments[group_].size;
        count([&](FileTrace& trace) {
            ++trace.segments_read;
            trace.bytes_read += bytes;
        });
        return {};
    }

    /// Computes a condition on one column for its entries instead of its rows.
    Result<void> answer(Task& task) {
        const Condition& condition = *task.condition;
        if (!condition.alone_safe || condition.columns.size() != 1)
            return {};
        const std::size_t column = condition.columns[0];
        // A column that comes later might not be needed at all.
        if (!condition.safe && !values_[column])
            return {};
        QUARRY_CHECK(load(column));
        const storage::SegmentValues& values = *values_[column];
        if (!values.has_codes())
            return {};
        Answers answers;
        answers.entries.resize(values.entry_count());
        DataChunk chunk;
        chunk.columns.resize(values_.size());
        for (std::size_t begin = 0; begin < values.entry_count(); begin += default_vector_size) {
            chunk.size = std::min(default_vector_size, values.entry_count() - begin);
            chunk.columns[column] = values.entries().from(begin);
            QUARRY_TRY_CONST(chosen,
                             select_rows(condition.expression, chunk, SelectionVector::all(chunk.size)));
            chosen.for_each([&](std::size_t entry) { answers.entries[begin + entry] = 1; });
            answers.any = answers.any || !chosen.empty();
        }
        if (values.has_nulls()) {
            chunk.size = 1;
            chunk.columns[column] = Vector::null(values.entries().type());
            QUARRY_TRY_CONST(chosen, select_rows(condition.expression, chunk, SelectionVector::all(1)));
            answers.null = !chosen.empty();
            answers.any = answers.any || answers.null;
        }
        task.answers = std::move(answers);
        return {};
    }

    Result<void> run_chunk(const std::vector<Task>& tasks, std::size_t begin) {
        DataChunk chunk;
        chunk.size = std::min(options_.vector_size, rows_ - begin);
        chunk.selection = SelectionVector::all(chunk.size);
        chunk.columns.resize(values_.size());
        std::vector<bool> filled(values_.size());
        const auto fill = [&](std::size_t column) -> Result<void> {
            if (filled[column])
                return {};
            QUARRY_CHECK(load(column));
            const Tracer::Timer timer(options_.tracer, step_);
            chunk.columns[column] = values_[column]->rows(begin, chunk.size);
            filled[column] = true;
            return {};
        };
        if (step_ != nullptr && counts_rows_) {
            step_->rows += chunk.size;
            ++step_->chunks;
        }
        for (const Task& task : tasks) {
            if (chunk.selection.empty())
                return {};
            if (const auto& answers = task.answers) {
                keep(*answers, *values_[task.condition->columns[0]], begin, chunk.selection);
                continue;
            }
            for (const std::size_t column : task.condition->columns)
                QUARRY_CHECK(fill(column));
            QUARRY_ASSIGN(chunk.selection, select_rows(task.condition->expression, chunk, chunk.selection));
        }
        if (chunk.selection.empty())
            return {};
        for (std::size_t column = 0; column < values_.size(); ++column)
            QUARRY_CHECK(fill(column));
        return next_.push(std::move(chunk));
    }

    static void keep(const Answers& answers, const storage::SegmentValues& values, std::size_t begin,
                     SelectionVector& selection) {
        const std::uint32_t* const codes = values.codes().data() + begin;
        if (!values.has_nulls()) {
            selection = selection.where([&](std::size_t row) { return answers.entries[codes[row]] != 0; });
            return;
        }
        selection = selection.where([&](std::size_t row) {
            return values.is_valid(begin + row) ? answers.entries[codes[row]] != 0 : answers.null;
        });
    }

    template <class Change>
    void count(Change change) const {
        if (file_trace_ != nullptr)
            change(*file_trace_);
    }
    void skip_the_rest() const {
        const auto skipped = std::ranges::count_if(values_, [](const auto& values) { return !values; });
        count([&](FileTrace& trace) { trace.segments_skipped += static_cast<std::uint64_t>(skipped); });
    }

    const bind::Scan& scan_;
    const storage::StoredTable& table_;
    const ExecuteOptions& options_;
    Sink& next_;
    StepTrace* step_;
    FileTrace* file_trace_ = nullptr;
    bool counts_rows_; // otherwise the sink behind the scan does it
    std::vector<Condition> conditions_;

    std::size_t group_ = 0;
    std::size_t rows_ = 0; // in the group
    std::vector<std::unique_ptr<const storage::SegmentValues>>
        values_; // of the group, for each column of the scan
};

} // namespace

Result<void> scan_file(const bind::Plan& plan, const std::vector<Expression>& conditions,
                       const ExecuteOptions& options, Sink& next) {
    return FileScan(plan, conditions, options, next).run();
}

} // namespace quarry::exec

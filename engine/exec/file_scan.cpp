#include "engine/exec/file_scan.hpp"

#include "engine/exec/evaluate.hpp"
#include "engine/exec/zones.hpp"
#include "engine/opt/failure.hpp"
#include "engine/storage/table_file.hpp"

#include <algorithm>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

namespace quarry::exec {

using bind::Expression;
using bind::Operation;

/// What all workers share. It does not change, but for the row groups.
struct FileSource::Shape {
    struct Condition {
        Expression expression;
        std::vector<std::size_t> columns; // that it needs, each once
        bool safe = false;                // neither this one nor one in front of it can fail
        bool alone_safe = false;          // this one cannot fail
    };

    struct Group;

    const bind::Scan* scan;
    std::size_t vector_size;
    std::optional<std::size_t> step;
    std::optional<std::size_t> filter_step;
    std::vector<Condition> conditions;
    std::size_t part_rows = storage::group_rows; // of a morsel, which is a part of a row group
    std::vector<Group> groups;

    [[nodiscard]] std::size_t parts() const { return (storage::group_rows + part_rows - 1) / part_rows; }
};

namespace {

using Condition = FileSource::Shape::Condition;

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

struct Task {
    const Condition* condition;
    std::optional<Answers> answers;
};

/// A column of a row group, which the first worker that needs it reads.
struct Segment {
    std::mutex mutex; // while it is read
    std::unique_ptr<const storage::SegmentValues> owner;
    std::atomic<const storage::SegmentValues*> values = nullptr;
};

} // namespace

/// A row group while workers read parts of it.
struct FileSource::Shape::Group {
    std::mutex mutex; // while the first worker looks at the zone maps, and for `done`
    bool is_ready = false;
    std::size_t done = 0; // parts
    // These do not change any more when it is ready.
    bool is_skipped = false;
    std::vector<Task> tasks;
    std::unique_ptr<std::vector<Segment>> segments; // for each column of the scan
};

namespace {

/// Reads parts of row groups for one worker.
class GroupReader : public MorselWork {
  public:
    GroupReader(FileSource::Shape& shape, Worker& worker, Sink& next, const Stage& stage)
        : shape_(shape), scan_(*shape.scan), table_(*scan_.table->stored), conditions_(shape.conditions),
          worker_(worker), next_(next), stage_(stage) {
        if (worker.trace() != nullptr && shape.step)
            step_ = &worker.trace()->step(*shape.step);
        if (step_ != nullptr)
            file_trace_ = &step_->file.emplace();
    }

    Result<void> run(std::uint64_t morsel) override {
        // Everything but the reading is the work of the filter.
        const WorkerTrace::Timer timer(worker_.trace(),
                                       shape_.filter_step ? shape_.filter_step : shape_.step);
        const auto number = static_cast<std::size_t>(morsel);
        return run_part(number / shape_.parts(), number % shape_.parts() * shape_.part_rows);
    }

  private:
    Result<void> run_part(std::size_t number, std::size_t begin) {
        FileSource::Shape::Group& group = shape_.groups[number];
        group_ = number;
        const std::size_t rows = std::min(storage::group_rows, table_.rows - number * storage::group_rows);
        {
            const std::scoped_lock lock(group.mutex);
            if (!group.is_ready) {
                group.segments = std::make_unique<std::vector<Segment>>(scan_.columns.size());
                segments_ = group.segments.get();
                group.tasks.clear();
                QUARRY_ASSIGN(group.is_skipped, prepare(group.tasks));
                if (group.is_skipped)
                    count([&](FileTrace& trace) { trace.rows_skipped += rows; });
                group.is_ready = true;
            }
            segments_ = group.segments.get();
        }
        const std::size_t end = std::min(begin + shape_.part_rows, rows);
        for (std::size_t from = begin; from < end && !group.is_skipped; from += shape_.vector_size) {
            if (!stage_.wants_more())
                return {};
            QUARRY_CHECK(worker_.check());
            QUARRY_CHECK(run_chunk(group.tasks, from, std::min(shape_.vector_size, end - from)));
        }
        const std::scoped_lock lock(group.mutex);
        if (++group.done == (rows + shape_.part_rows - 1) / shape_.part_rows) {
            skip_the_rest();
            // Rows that are kept for a while hold on to their segment themselves.
            group.segments.reset();
            group.tasks.clear();
        }
        return {};
    }

    /// What is the same for all parts of a row group. True if no row of it is wanted.
    Result<bool> prepare(std::vector<Task>& tasks) {
        if (!look_at_zones(tasks)) {
            count([](FileTrace& trace) { ++trace.groups_skipped; });
            return true;
        }
        for (Task& task : tasks) {
            QUARRY_CHECK(answer(task));
            if (task.condition->safe && task.answers && !task.answers->any) {
                count([](FileTrace& trace) { ++trace.groups_read; });
                return true;
            }
        }
        count([](FileTrace& trace) { ++trace.groups_read; });
        // Answers for codes are cheaper than anything else, and may go first where nothing can fail.
        const auto safe_end =
            std::ranges::find_if(tasks, [](const Task& task) { return !task.condition->safe; });
        std::ranges::stable_partition(tasks.begin(), safe_end,
                                      [](const Task& task) { return task.answers.has_value(); });
        return false;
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

    [[nodiscard]] const storage::SegmentValues* loaded(std::size_t column) const {
        return (*segments_)[column].values.load(std::memory_order_acquire);
    }
    Result<void> load(std::size_t column) {
        if (loaded(column) != nullptr)
            return {};
        QUARRY_CHECK(worker_.check());
        const WorkerTrace::Timer timer(worker_.trace(), shape_.step);
        Segment& segment = (*segments_)[column];
        const std::scoped_lock lock(segment.mutex);
        if (segment.owner != nullptr)
            return {}; // another worker was faster
        QUARRY_TRY(values, table_.read_segment(scan_.columns[column], group_));
        segment.owner = std::make_unique<const storage::SegmentValues>(std::move(values));
        segment.values.store(segment.owner.get(), std::memory_order_release);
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
        if (!condition.safe && loaded(column) == nullptr)
            return {};
        QUARRY_CHECK(load(column));
        const storage::SegmentValues& values = *loaded(column);
        if (!values.has_codes())
            return {};
        Answers answers;
        answers.entries.resize(values.entry_count());
        DataChunk chunk;
        chunk.columns.resize(scan_.columns.size());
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

    Result<void> run_chunk(const std::vector<Task>& tasks, std::size_t begin, std::size_t count) {
        DataChunk chunk;
        chunk.size = count;
        chunk.selection = SelectionVector::all(chunk.size);
        chunk.columns.resize(scan_.columns.size());
        std::vector<bool> filled(scan_.columns.size());
        const auto fill = [&](std::size_t column) -> Result<void> {
            if (filled[column])
                return {};
            QUARRY_CHECK(load(column));
            const WorkerTrace::Timer timer(worker_.trace(), shape_.step);
            chunk.columns[column] = loaded(column)->rows(begin, chunk.size);
            filled[column] = true;
            return {};
        };
        if (step_ != nullptr && shape_.filter_step) {
            step_->rows += chunk.size;
            ++step_->chunks;
        }
        for (const Task& task : tasks) {
            if (chunk.selection.empty())
                return {};
            if (const auto& answers = task.answers) {
                keep(*answers, *loaded(task.condition->columns[0]), begin, chunk.selection);
                continue;
            }
            for (const std::size_t column : task.condition->columns)
                QUARRY_CHECK(fill(column));
            QUARRY_ASSIGN(chunk.selection, select_rows(task.condition->expression, chunk, chunk.selection));
        }
        if (chunk.selection.empty())
            return {};
        for (std::size_t column = 0; column < scan_.columns.size(); ++column)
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
        const auto skipped = std::ranges::count_if(
            *segments_, [](const Segment& segment) { return segment.owner == nullptr; });
        count([&](FileTrace& trace) { trace.segments_skipped += static_cast<std::uint64_t>(skipped); });
    }

    FileSource::Shape& shape_;
    const bind::Scan& scan_;
    const storage::StoredTable& table_;
    const std::vector<Condition>& conditions_;
    const Worker& worker_;
    Sink& next_;
    const Stage& stage_;
    StepTrace* step_ = nullptr;
    FileTrace* file_trace_ = nullptr;

    std::size_t group_ = 0;
    std::vector<Segment>* segments_ = nullptr; // of the group
};

} // namespace

FileSource::FileSource(const bind::Scan& scan, const std::vector<Expression>& conditions,
                       const Execution& execution, std::optional<std::size_t> step,
                       std::optional<std::size_t> filter_step)
    : shape_(std::make_unique<Shape>()) {
    const ExecuteOptions& options = execution.options();
    shape_->scan = &scan;
    shape_->vector_size = options.vector_size;
    shape_->step = step;
    shape_->filter_step = filter_step;
    for (const Expression& condition : conditions)
        split(condition, shape_->conditions);
    const std::size_t groups = scan.table->stored->groups();
    shape_->groups = std::vector<Shape::Group>(groups);
    // A few parts for each worker, so that they end at about the same time.
    static constexpr std::size_t least = 8'192;
    const std::size_t parts =
        execution.threads() == 1 || groups == 0
            ? 1
            : std::clamp<std::size_t>(4 * execution.threads() / groups, 1, storage::group_rows / least);
    const std::size_t wanted = options.morsel_rows != 0 ? options.morsel_rows : storage::group_rows / parts;
    // Whole chunks, so that they are the same with any number of threads.
    const std::size_t chunks = (wanted + options.vector_size - 1) / options.vector_size;
    shape_->part_rows = std::min(chunks * options.vector_size, storage::group_rows);
}

FileSource::~FileSource() = default;

std::uint64_t FileSource::morsels() const {
    const std::size_t rows = shape_->scan->table->stored->rows;
    const std::size_t last = rows % storage::group_rows;
    return std::uint64_t{rows / storage::group_rows} * shape_->parts() +
           (last + shape_->part_rows - 1) / shape_->part_rows;
}

Result<std::unique_ptr<MorselWork>> FileSource::open(Worker& worker, Sink& next, const Stage& stage) {
    return std::make_unique<GroupReader>(*shape_, worker, next, stage);
}

} // namespace quarry::exec

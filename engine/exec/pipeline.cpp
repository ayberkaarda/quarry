#include "engine/exec/pipeline.hpp"

#include "engine/common/column.hpp"
#include "engine/common/guard.hpp"

#include <algorithm>
#include <format>
#include <mutex>

namespace quarry::exec {

namespace {

/// Large enough that taking one costs nothing, and small enough that all workers end at the same time.
constexpr std::size_t usual_morsel = 65'536;

/// A worker keeps small blocks for each partition. With less memory for each of them, some
/// threads do nothing.
constexpr std::uint64_t memory_of_worker = std::uint64_t{128} * 1'024;

} // namespace

// ---- columns

class ColumnSource::Work : public MorselWork {
  public:
    Work(const ColumnSource& source, const Worker& worker, Sink& next, const Stage& stage)
        : source_(source), worker_(worker), next_(next), stage_(stage) {}

    Result<void> run(std::uint64_t morsel) override {
        const std::size_t first = static_cast<std::size_t>(morsel) * source_.morsel_rows_;
        const std::size_t end = std::min(first + source_.morsel_rows_, source_.rows_);
        for (std::size_t begin = first; begin < end && stage_.wants_more(); begin += source_.vector_size_) {
            QUARRY_CHECK(worker_.check());
            DataChunk chunk;
            chunk.size = std::min(source_.vector_size_, end - begin);
            chunk.selection = SelectionVector::all(chunk.size);
            chunk.columns.reserve(source_.columns_.size());
            for (const auto& column : source_.columns_)
                chunk.columns.push_back(Column::slice(column, begin, chunk.size));
            QUARRY_CHECK(next_.push(std::move(chunk)));
        }
        return {};
    }

  private:
    const ColumnSource& source_;
    const Worker& worker_;
    Sink& next_;
    const Stage& stage_;
};

ColumnSource::ColumnSource(std::vector<std::shared_ptr<const Column>> columns, std::size_t rows,
                           const ExecuteOptions& options)
    : columns_(std::move(columns)), rows_(rows), vector_size_(options.vector_size) {
    // Only the last chunk of a table is smaller than the others, so a chunk never depends on the morsels.
    const std::size_t wanted = options.morsel_rows == 0 ? usual_morsel : options.morsel_rows;
    morsel_rows_ = (wanted + vector_size_ - 1) / vector_size_ * vector_size_;
}

std::uint64_t ColumnSource::morsels() const { return (rows_ + morsel_rows_ - 1) / morsel_rows_; }

Result<std::unique_ptr<MorselWork>> ColumnSource::open(Worker& worker, Sink& next, const Stage& stage) {
    return std::make_unique<Work>(*this, worker, next, stage);
}

// ---- execution

Execution::Execution(const ExecuteOptions& options, std::size_t operators)
    : options_(options), given_up_(options.workers, options.cancel),
      budget_(options.memory_limit, operators, &given_up_) {
    if (options.workers == nullptr)
        return;
    threads_ = options.workers->count();
    if (budget_.is_limited() && operators > 0) {
        const std::uint64_t each = options.worker_memory == 0 ? memory_of_worker : options.worker_memory;
        const std::uint64_t most = budget_.promise() / each;
        threads_ = static_cast<std::size_t>(std::clamp<std::uint64_t>(most, 1, threads_));
    }
}

std::size_t Execution::workers_for(std::uint64_t rows) const {
    if (options_.morsel_rows != 0)
        return threads_;
    static constexpr std::uint64_t worth_it = 8'192;
    return static_cast<std::size_t>(std::clamp<std::uint64_t>(rows / worth_it, 1, threads_));
}

Result<std::unique_ptr<storage::SpillFile>> Execution::create_spill_file() const {
    if (options_.spill_files != nullptr)
        return options_.spill_files->create();
    return fail(ErrorCode::memory,
                std::format("the query needs more memory than the limit of {}, and it has no place for "
                            "temporary files",
                            size_text(budget_.limit())),
                "give the query more memory");
}

/// What the workers of one pipeline share.
class Execution::Run {
  public:
    Run(Execution& execution, std::uint64_t count, std::optional<std::size_t> step, const Stage* stage,
        const Open& open)
        : execution_(execution), tracer_(execution.tracer()), step_(step), stage_(stage), open_(open),
          count_(count), first_(execution.next_morsel_) {}

    void work(std::size_t number) {
        std::optional<WorkerTrace> trace;
        // Until it has a morsel, its errors are those of the first one.
        Worker worker(number, execution_.options().cancel, &last_, nullptr);
        worker.set_morsel(first_);
        auto done = guarded([&]() -> Result<void> {
            if (tracer_ == nullptr)
                return take_morsels(worker);
            trace.emplace(tracer_->make_worker());
            worker = Worker(number, execution_.options().cancel, &last_, &*trace);
            worker.set_morsel(first_);
            const WorkerTrace::Timer timer(&*trace, step_);
            return take_morsels(worker);
        });
        if (done && trace) {
            done = guarded([&]() -> Result<void> {
                tracer_->add(*trace);
                const std::scoped_lock lock(mutex_);
                slices_.insert(slices_.end(), trace->slices().begin(), trace->slices().end());
                return {};
            });
        }
        if (!done)
            keep(std::move(done.error()), worker.morsel());
    }

    [[nodiscard]] std::optional<Error> take_error() { return std::move(error_); }
    [[nodiscard]] std::vector<MorselSlice> take_slices() { return std::move(slices_); }

  private:
    Result<void> take_morsels(Worker& worker) {
        QUARRY_TRY_CONST(work, open_(worker));
        while (stage_ == nullptr || stage_->wants_more()) {
            const std::uint64_t morsel = next_.fetch_add(1, std::memory_order_relaxed);
            if (morsel >= count_)
                break;
            worker.set_morsel(first_ + morsel);
            QUARRY_CHECK(worker.check());
            const std::chrono::nanoseconds begin =
                tracer_ == nullptr ? std::chrono::nanoseconds() : tracer_->now();
            QUARRY_CHECK(work->run(morsel));
            if (tracer_ != nullptr)
                worker.trace()->add_slice({worker.number(), morsel, 1, begin, tracer_->now()});
        }
        // What is left has no order, so it comes after everything else.
        worker.set_morsel(first_ + count_);
        return work->finish();
    }

    /// The error of the first morsel stays, and stops all later ones.
    void keep(Error error, std::uint64_t morsel) {
        const std::scoped_lock lock(mutex_);
        if (error_ && error_morsel_ <= morsel)
            return;
        error_ = std::move(error);
        error_morsel_ = morsel;
        last_.store(morsel, std::memory_order_relaxed);
    }

    Execution& execution_;
    Tracer* tracer_;
    std::optional<std::size_t> step_;
    const Stage* stage_;
    const Open& open_;
    std::uint64_t count_;
    std::uint64_t first_;
    std::atomic<std::uint64_t> next_ = 0;
    std::atomic<std::uint64_t> last_ = UINT64_MAX;
    std::mutex mutex_; // for everything below
    std::optional<Error> error_;
    std::uint64_t error_morsel_ = 0;
    std::vector<MorselSlice> slices_;
};

Result<void> Execution::run_morsels(std::uint64_t count, std::size_t most_workers,
                                    std::vector<std::size_t> steps, const Stage* stage, const Open& open) {
    if (next_morsel_ + count >= RowPlaces::most_morsels)
        return fail(ErrorCode::limit, "the query has too many rows");
    const auto workers = static_cast<std::size_t>(
        std::max<std::uint64_t>(std::min<std::uint64_t>({threads_, most_workers, count}), 1));
    PipelineTrace trace;
    if (tracer() != nullptr) {
        trace.morsels = count;
        trace.workers = workers;
        trace.begin = tracer()->now();
    }
    Run run(*this, count, steps.empty() ? std::nullopt : std::optional(steps.front()), stage, open);
    // One more for what the workers do after their last morsel.
    next_morsel_ += count + 1;
    if (workers == 1)
        run.work(0);
    else
        options_.workers->run(workers, [&](std::size_t number) { run.work(number); });
    // Whoever cancels does not want to know what else went wrong.
    if (auto error = run.take_error(); error && (stage == nullptr || stage->wants_more())) {
        given_up_.set();
        return options_.cancel.is_cancelled() ? cancelled() : std::unexpected(std::move(*error));
    }
    if (tracer() != nullptr) {
        trace.steps = std::move(steps);
        trace.end = tracer()->now();
        trace.slices = run.take_slices();
        tracer()->add(std::move(trace));
    }
    return {};
}

Result<void> Execution::run(Source& source, Stage& stage) {
    class Work : public MorselWork {
      public:
        Work(Stage& stage, const Worker& worker, SinkPtr sink, std::unique_ptr<MorselWork> work)
            : stage_(stage), worker_(worker), sink_(std::move(sink)), work_(std::move(work)) {}
        Result<void> run(std::uint64_t morsel) override {
            QUARRY_CHECK(stage_.begin_morsel(worker_));
            if (!stage_.wants_more())
                return {};
            QUARRY_CHECK(work_->run(morsel));
            return sink_->end_morsel();
        }
        Result<void> finish() override { return sink_->finish(); }

      private:
        Stage& stage_;
        const Worker& worker_;
        SinkPtr sink_;
        std::unique_ptr<MorselWork> work_;
    };
    std::vector<std::size_t> steps;
    if (tracer() != nullptr)
        stage.add_steps(steps);
    stage.begin(next_morsel_);
    auto done =
        run_morsels(source.morsels(), std::min(source.most_workers(), stage.most_workers()), std::move(steps),
                    &stage, [&](Worker& worker) -> Result<std::unique_ptr<MorselWork>> {
                        QUARRY_TRY(sink, stage.open(worker));
                        QUARRY_TRY(work, source.open(worker, *sink, stage));
                        return std::make_unique<Work>(stage, worker, std::move(sink), std::move(work));
                    });
    stage.end();
    return done;
}

Result<void> Execution::run_tasks(std::optional<std::size_t> step, std::uint64_t count,
                                  std::size_t most_workers,
                                  const std::function<Result<void>(Worker&, std::uint64_t)>& task) {
    class Work : public MorselWork {
      public:
        Work(Worker& worker, const std::function<Result<void>(Worker&, std::uint64_t)>& task)
            : worker_(worker), task_(task) {}
        Result<void> run(std::uint64_t morsel) override { return task_(worker_, morsel); }

      private:
        Worker& worker_;
        const std::function<Result<void>(Worker&, std::uint64_t)>& task_;
    };
    std::vector<std::size_t> steps;
    if (step)
        steps.push_back(*step);
    return run_morsels(count, most_workers, std::move(steps), nullptr,
                       [&](Worker& worker) -> Result<std::unique_ptr<MorselWork>> {
                           return std::make_unique<Work>(worker, task);
                       });
}

Result<bool> Execution::make_room(const OperatorMemory& memory, std::uint64_t bytes) {
    // The ones that began first are the last ones to go on.
    for (SpillingStep* const step : collecting_) {
        while (memory.available() < bytes) {
            if (options_.cancel.should_stop())
                return cancelled();
            QUARRY_TRY_CONST(more, step->spill_one());
            if (!more)
                break;
        }
    }
    return memory.available() >= bytes;
}

Execution::Collecting::Collecting(Execution& execution, SpillingStep& step)
    : execution_(execution), step_(&step) {
    execution.collecting_.push_back(&step);
}

void Execution::Collecting::end() {
    if (step_ != nullptr)
        std::erase(execution_.collecting_, step_);
    step_ = nullptr;
}

void Execution::free_parts(std::uint64_t bytes, std::size_t count,
                           const std::function<void(std::size_t)>& free) const noexcept {
    static constexpr std::uint64_t many = std::uint64_t{16} << 20U;
    if (threads_ == 1 || bytes < many || given_up_)
        return;
    const auto done = guarded([&] {
        return quarry::run_tasks(options_.workers, count, [&](std::size_t index) -> Result<void> {
            free(index);
            return {};
        });
    });
    if (!done)
        return; // the destructor frees what is left
}

} // namespace quarry::exec

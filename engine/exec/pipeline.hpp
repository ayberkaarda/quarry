#pragma once

#include "engine/common/cancel.hpp"
#include "engine/common/vector.hpp"
#include "engine/common/workers.hpp"
#include "engine/exec/memory.hpp"
#include "engine/exec/trace.hpp"
#include "engine/storage/spill.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

/// A pipeline takes the rows of one source, pushes them through steps that need nothing but
/// the current chunk, and ends in a step that keeps something of all rows. The source is cut
/// into morsels. Every worker takes the next one that nobody has, and pushes its rows through
/// sinks of its own. docs/internals/execution.md tells the whole story.
namespace quarry::exec {

struct ExecuteOptions {
    /// Rows in a chunk, at least 1. It never changes a result.
    std::size_t vector_size = default_vector_size;
    /// Rows in a morsel of a table in memory. 0 is the usual number. For tests, which
    /// want many of them in small tables.
    std::size_t morsel_rows = 0;
    /// Without them everything runs in the thread of the caller.
    Workers* workers = nullptr;
    /// For all joins, aggregates and sorts together, in bytes. 0 is no limit.
    std::uint64_t memory_limit = 0;
    /// Where rows go that have no room in memory. Without it that is an error.
    std::shared_ptr<storage::SpillFiles> spill_files{};
    CancelToken cancel{};
    /// How much memory of a promise is worth a worker. 0 is the usual number. For tests, which want many
    /// workers with little memory.
    std::uint64_t worker_memory = 0;
    /// Measures the steps, if there is one. It is made for the same plan.
    Tracer* tracer = nullptr;
};

/// One thread while it works for one pipeline.
class Worker {
  public:
    Worker(std::size_t number, const CancelToken& cancel, const std::atomic<std::uint64_t>* last_morsel,
           WorkerTrace* trace)
        : number_(number), trace_(trace), cancel_(&cancel), last_morsel_(last_morsel) {}

    [[nodiscard]] std::size_t number() const { return number_; }
    [[nodiscard]] WorkerTrace* trace() const { return trace_; }
    /// The number of the morsel, which goes on from one pipeline of a query to the next.
    /// So a later row has a larger one.
    [[nodiscard]] std::uint64_t morsel() const { return morsel_; }
    void set_morsel(std::uint64_t morsel) { morsel_ = morsel; }

    /// Every loop asks this at least once for a chunk, or for as much work as one. An error
    /// means that this worker has to stop, because the query was cancelled or because an
    /// earlier morsel has an error.
    [[nodiscard]] Result<void> check() const {
        if (cancel_->should_stop())
            return cancelled();
        if (last_morsel_ != nullptr && morsel_ > last_morsel_->load(std::memory_order_relaxed))
            return cancelled();
        return {};
    }

  private:
    std::size_t number_;
    std::uint64_t morsel_ = 0;
    WorkerTrace* trace_;
    const CancelToken* cancel_;
    const std::atomic<std::uint64_t>* last_morsel_;
};

/// Gives numbers to rows in their order: the morsel, and the row in it.
class RowPlaces {
  public:
    static constexpr unsigned row_bits = 40;
    static constexpr std::uint64_t most_morsels = std::uint64_t{1} << (63U - row_bits);

    /// The place of the first of `rows` rows that come now.
    [[nodiscard]] std::uint64_t next(const Worker& worker, std::size_t rows) {
        if (worker.morsel() != morsel_) {
            morsel_ = worker.morsel();
            rows_ = 0;
        }
        const std::uint64_t place = (morsel_ << row_bits) + rows_;
        rows_ += rows;
        return place;
    }

  private:
    std::uint64_t morsel_ = UINT64_MAX;
    std::uint64_t rows_ = 0;
};

/// What one worker pushes its chunks into. Only this worker uses it.
class Sink {
  public:
    Sink() = default;
    Sink(const Sink&) = delete;
    Sink& operator=(const Sink&) = delete;
    Sink(Sink&&) = delete;
    Sink& operator=(Sink&&) = delete;
    virtual ~Sink() = default;

    /// The chunk may have no rows left.
    [[nodiscard]] virtual Result<void> push(DataChunk chunk) = 0;
    /// After the last chunk of a morsel, if there was no error.
    [[nodiscard]] virtual Result<void> end_morsel() { return {}; }
    /// After the last morsel of this worker. Here it hands over what it has kept.
    [[nodiscard]] virtual Result<void> finish() { return {}; }
};
using SinkPtr = std::unique_ptr<Sink>;

/// A sink of a step that only looks at the current chunk.
class PassingSink : public Sink {
  public:
    explicit PassingSink(SinkPtr next) : next_(std::move(next)) {}
    [[nodiscard]] Result<void> end_morsel() override { return next_->end_morsel(); }
    [[nodiscard]] Result<void> finish() override { return next_->finish(); }

  protected:
    [[nodiscard]] Sink& next() const { return *next_; }

  private:
    SinkPtr next_;
};

/// A step of the plan as the target of a pipeline. All workers share it, and each gets a
/// sink. The parts of a UNION ALL are several pipelines with the same stage.
class Stage {
  public:
    Stage() = default;
    Stage(const Stage&) = delete;
    Stage& operator=(const Stage&) = delete;
    Stage(Stage&&) = delete;
    Stage& operator=(Stage&&) = delete;
    virtual ~Stage() = default;

    [[nodiscard]] virtual Result<SinkPtr> open(Worker& worker) = 0;
    /// False if no further row can change the result, here and in all stages after this.
    /// That a stage gives no more rows never says why. So whoever has rows left asks the
    /// stage that would get them. A stage that only passes rows on asks the next one.
    [[nodiscard]] virtual bool wants_more() const { return true; }
    /// More workers than these have nothing to do.
    [[nodiscard]] virtual std::size_t most_workers() const { return SIZE_MAX; }
    /// Before a pipeline begins, with the number of its first morsel.
    virtual void begin(std::uint64_t /*first_morsel*/) {}
    /// Before a worker looks at a morsel. It may wait here until it is worth it.
    [[nodiscard]] virtual Result<void> begin_morsel(const Worker& /*worker*/) { return {}; }
    /// After the last worker of a pipeline, also if there was an error. No chunk stays longer
    /// than this, because the rows that it points to may be gone afterwards.
    virtual void end() {}
    /// The step whose work a push is, for the trace.
    [[nodiscard]] virtual std::optional<std::size_t> step() const { return std::nullopt; }
    /// Adds the numbers of the steps that a chunk goes through.
    virtual void add_steps(std::vector<std::size_t>& steps) const {
        if (const auto own = step())
            steps.push_back(*own);
    }
};

/// A stage of a step that only looks at the current chunk.
class PassingStage : public Stage {
  public:
    explicit PassingStage(Stage& next) : next_(next) {}
    [[nodiscard]] bool wants_more() const override { return next_.wants_more(); }
    [[nodiscard]] std::size_t most_workers() const override { return next_.most_workers(); }
    void begin(std::uint64_t first_morsel) override { next_.begin(first_morsel); }
    [[nodiscard]] Result<void> begin_morsel(const Worker& worker) override {
        return next_.begin_morsel(worker);
    }
    void end() override { next_.end(); }
    void add_steps(std::vector<std::size_t>& steps) const override { next_.add_steps(steps); }

  protected:
    [[nodiscard]] Stage& next() const { return next_; }

  private:
    Stage& next_;
};

/// What one worker does with the morsels that it gets.
class MorselWork {
  public:
    MorselWork() = default;
    MorselWork(const MorselWork&) = delete;
    MorselWork& operator=(const MorselWork&) = delete;
    MorselWork(MorselWork&&) = delete;
    MorselWork& operator=(MorselWork&&) = delete;
    virtual ~MorselWork() = default;

    /// Counted from 0 in each pipeline.
    [[nodiscard]] virtual Result<void> run(std::uint64_t morsel) = 0;
    /// After the last one of this worker.
    [[nodiscard]] virtual Result<void> finish() { return {}; }
};

/// Where the rows of a pipeline come from.
class Source {
  public:
    Source() = default;
    Source(const Source&) = delete;
    Source& operator=(const Source&) = delete;
    Source(Source&&) = delete;
    Source& operator=(Source&&) = delete;
    virtual ~Source() = default;

    [[nodiscard]] virtual std::uint64_t morsels() const = 0;
    /// `next` belongs to the same worker and to `stage`, and lives longer.
    [[nodiscard]] virtual Result<std::unique_ptr<MorselWork>> open(Worker& worker, Sink& next,
                                                                   const Stage& stage) = 0;
    /// More workers than these have nothing to do or no memory.
    [[nodiscard]] virtual std::size_t most_workers() const { return SIZE_MAX; }
};

/// Columns of equal length.
class ColumnSource : public Source {
  public:
    ColumnSource(std::vector<std::shared_ptr<const Column>> columns, std::size_t rows,
                 const ExecuteOptions& options);

    [[nodiscard]] std::uint64_t morsels() const override;
    [[nodiscard]] Result<std::unique_ptr<MorselWork>> open(Worker& worker, Sink& next,
                                                           const Stage& stage) override;

  private:
    class Work;
    std::vector<std::shared_ptr<const Column>> columns_;
    std::size_t rows_;
    std::size_t vector_size_;
    std::size_t morsel_rows_;
};

/// A step that keeps rows and can move them to files.
class SpillingStep {
  public:
    SpillingStep() = default;
    SpillingStep(const SpillingStep&) = delete;
    SpillingStep(SpillingStep&&) = delete;
    SpillingStep& operator=(const SpillingStep&) = delete;
    SpillingStep& operator=(SpillingStep&&) = delete;
    virtual ~SpillingStep() = default;

    /// Moves some rows. False if there are none in memory.
    [[nodiscard]] virtual Result<bool> spill_one() = 0;
};

/// One query while it runs.
class Execution {
  public:
    /// `operators` is how many steps will keep rows.
    Execution(const ExecuteOptions& options, std::size_t operators);

    [[nodiscard]] const ExecuteOptions& options() const { return options_; }
    [[nodiscard]] MemoryBudget& budget() { return budget_; }
    [[nodiscard]] Tracer* tracer() const { return options_.tracer; }
    [[nodiscard]] std::size_t threads() const { return threads_; }
    /// How many workers are worth it for steps that look at this many rows.
    [[nodiscard]] std::size_t workers_for(std::uint64_t rows) const;

    /// Runs a pipeline. Of several errors it gives the one in the first morsel, which is the
    /// one that a single worker meets first. An error behind the last row that a LIMIT needed is none.
    [[nodiscard]] Result<void> run(Source& source, Stage& stage);
    /// Calls `task` with the numbers from 0 to `count` - 1, each once, by many workers.
    [[nodiscard]] Result<void> run_tasks(std::optional<std::size_t> step, std::uint64_t count,
                                         std::size_t most_workers,
                                         const std::function<Result<void>(Worker&, std::uint64_t)>& task);
    /// Before a destructor: lets all workers call `free` with the numbers from 0 to `count` - 1 if they
    /// have many bytes. Giving many blocks back to the system takes as long as filling them. What is
    /// still there afterwards is left to the destructor, as everything is if the query is given up.
    void free_parts(std::uint64_t bytes, std::size_t count,
                    const std::function<void(std::size_t)>& free) const noexcept;

    /// A worker for the thread of the caller, outside of pipelines.
    [[nodiscard]] Worker own_worker(WorkerTrace* trace = nullptr) const {
        return {0, options_.cancel, nullptr, trace};
    }
    /// For rows without room in memory. The error says why there is none.
    [[nodiscard]] Result<std::unique_ptr<storage::SpillFile>> create_spill_file() const;

    /// Between two pipelines, when no other worker runs: the steps that still collect rows move them to files
    /// until `memory` can have so many bytes. False if that is not enough.
    [[nodiscard]] Result<bool> make_room(const OperatorMemory& memory, std::uint64_t bytes);
    /// A step that collects rows, from the beginning until `end`.
    class Collecting {
      public:
        Collecting(Execution& execution, SpillingStep& step);
        ~Collecting() { end(); }
        Collecting(const Collecting&) = delete;
        Collecting(Collecting&&) = delete;
        Collecting& operator=(const Collecting&) = delete;
        Collecting& operator=(Collecting&&) = delete;
        void end();

      private:
        Execution& execution_;
        SpillingStep* step_;
    };

  private:
    class Run;
    using Open = std::function<Result<std::unique_ptr<MorselWork>>(Worker&)>;
    [[nodiscard]] Result<void> run_morsels(std::uint64_t count, std::size_t most_workers,
                                           std::vector<std::size_t> steps, const Stage* stage,
                                           const Open& open);

    const ExecuteOptions& options_;
    GivenUp given_up_;
    MemoryBudget budget_;
    std::vector<SpillingStep*> collecting_;
    std::size_t threads_ = 1;
    std::uint64_t next_morsel_ = 0;
};

} // namespace quarry::exec

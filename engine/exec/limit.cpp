#include "engine/exec/limit.hpp"

#include <algorithm>
#include <chrono>
#include <utility>

namespace quarry::exec {

namespace {

/// A worker keeps so many chunks before it waits.
constexpr std::size_t most_chunks = 64;

} // namespace

class LimitStage::LimitSink : public Sink {
  public:
    LimitSink(LimitStage& stage, Worker& worker) : stage_(stage), worker_(worker) {}

    Result<void> push(DataChunk chunk) override {
        // No morsel can give more rows than the whole step.
        const auto count =
            static_cast<std::size_t>(std::min<std::uint64_t>(chunk.selection.count(), stage_.most_ - rows_));
        if (count == 0)
            return {};
        rows_ += count;
        chunk.selection = chunk.selection.part(0, count);
        chunks_.push_back(std::move(chunk));
        if (chunks_.size() == most_chunks)
            QUARRY_CHECK(stage_.wait_for_turn(worker_));
        if (stage_.front_.load(std::memory_order_acquire) != worker_.morsel())
            return {};
        const WorkerTrace::Timer nobody(worker_.trace(), std::nullopt); // the stage measures this itself
        const std::scoped_lock lock(stage_.mutex_);
        return stage_.hand_on(std::exchange(chunks_, {}));
    }
    Result<void> end_morsel() override {
        rows_ = 0;
        return stage_.end_morsel(worker_, std::exchange(chunks_, {}));
    }

  private:
    LimitStage& stage_;
    Worker& worker_;
    std::uint64_t rows_ = 0; // of this morsel
    Chunks chunks_;
};

LimitStage::LimitStage(Execution& execution, RowsLeft& left, Stage& next)
    : execution_(execution), next_(next),
      most_(left.count && *left.count <= UINT64_MAX - left.skip ? left.skip + *left.count : UINT64_MAX),
      full_(left.is_used_up()), left_(left), worker_(execution.own_worker()) {}

Result<SinkPtr> LimitStage::open(Worker& worker) {
    const std::scoped_lock lock(mutex_);
    if (sink_ == nullptr) {
        if (execution_.tracer() != nullptr) {
            trace_.emplace(execution_.tracer()->make_worker());
            worker_ = execution_.own_worker(&*trace_);
        }
        QUARRY_ASSIGN(sink_, next_.open(worker_));
    }
    return std::make_unique<LimitSink>(*this, worker);
}

void LimitStage::begin(std::uint64_t first_morsel) {
    first_ = first_morsel;
    front_.store(first_morsel, std::memory_order_relaxed);
    next_.begin(first_morsel);
}

void LimitStage::end() {
    ready_.clear(); // nobody wants them any more
    next_.end();
}

template <class IsTime>
Result<void> LimitStage::wait(const Worker& worker, IsTime is_time) {
    const WorkerTrace::Timer nobody(worker.trace(), std::nullopt);
    std::unique_lock lock(mutex_);
    while (!is_time(front_.load(std::memory_order_relaxed))) {
        if (full_.load(std::memory_order_relaxed))
            return {};
        // An error or a cancelled query does not wake anybody.
        QUARRY_CHECK(worker.check());
        moved_.wait_for(lock, std::chrono::milliseconds(5));
    }
    return {};
}

Result<void> LimitStage::wait_for_turn(const Worker& worker) {
    return wait(worker, [&](std::uint64_t front) { return worker.morsel() <= front; });
}

/// The first morsel is often enough, so nobody else begins before it is at an end. Then more and
/// more of them run at the same time, but not so many that a lot of chunks wait.
Result<void> LimitStage::begin_morsel(const Worker& worker) {
    return wait(worker, [&](std::uint64_t front) {
        return worker.morsel() <=
               front + std::min<std::uint64_t>(2 * (front - first_), 4 * execution_.threads());
    });
}

Result<void> LimitStage::hand_on(Chunks chunks) {
    const WorkerTrace::Timer timer(worker_.trace(), next_.step());
    worker_.set_morsel(front_.load(std::memory_order_relaxed));
    for (DataChunk& chunk : chunks) {
        if (!wants_more())
            return {};
        const std::size_t count = chunk.selection.count();
        const auto skipped = static_cast<std::size_t>(std::min<std::uint64_t>(left_.skip, count));
        left_.skip -= skipped;
        std::size_t taken = count - skipped;
        if (left_.count) {
            taken = static_cast<std::size_t>(std::min<std::uint64_t>(taken, *left_.count));
            *left_.count -= taken;
        }
        if (taken > 0) {
            chunk.selection = chunk.selection.part(skipped, taken);
            QUARRY_CHECK(sink_->push(std::move(chunk)));
        }
        if (left_.is_used_up())
            full_.store(true, std::memory_order_release);
    }
    return {};
}

Result<void> LimitStage::end_morsel(const Worker& worker, Chunks chunks) {
    const WorkerTrace::Timer nobody(worker.trace(), std::nullopt);
    const std::scoped_lock lock(mutex_);
    if (worker.morsel() != front_.load(std::memory_order_relaxed)) {
        ready_.emplace(worker.morsel(), std::move(chunks));
        return {};
    }
    QUARRY_CHECK(hand_on(std::move(chunks)));
    while (true) {
        QUARRY_CHECK(sink_->end_morsel());
        const std::uint64_t front = front_.fetch_add(1, std::memory_order_acq_rel) + 1;
        const auto next = ready_.find(front);
        if (next == ready_.end())
            break;
        QUARRY_CHECK(hand_on(std::move(next->second)));
        ready_.erase(next);
    }
    moved_.notify_all();
    return {};
}

Result<void> LimitStage::finish() {
    if (sink_ == nullptr)
        return {};
    {
        const WorkerTrace::Timer timer(worker_.trace(), next_.step());
        QUARRY_CHECK(sink_->finish());
    }
    if (trace_)
        execution_.tracer()->add(*trace_, false);
    return {};
}

} // namespace quarry::exec

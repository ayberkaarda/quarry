#pragma once

#include "engine/exec/pipeline.hpp"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <vector>

namespace quarry::exec {

/// The rows that a LIMIT still has to skip and to give. The parts of a UNION ALL share it.
struct RowsLeft {
    std::uint64_t skip = 0;
    std::optional<std::uint64_t> count; // empty: all rows

    [[nodiscard]] bool is_used_up() const { return count == 0; }
};

/// LIMIT and OFFSET without an order. The workers look for rows at the same time, but the
/// rows go on in the order of the morsels, so they are the ones that a single worker finds.
///
/// The first morsel that is not at an end hands its chunks on at once. The others keep a few
/// chunks until it is their turn, and then wait. The stages behind it are used by one worker at a time.
class LimitStage : public Stage {
  public:
    LimitStage(Execution& execution, RowsLeft& left, Stage& next);

    [[nodiscard]] Result<SinkPtr> open(Worker& worker) override;
    [[nodiscard]] bool wants_more() const override {
        return !full_.load(std::memory_order_acquire) && next_.wants_more();
    }
    void begin(std::uint64_t first_morsel) override;
    [[nodiscard]] Result<void> begin_morsel(const Worker& worker) override;
    void end() override;
    [[nodiscard]] std::optional<std::size_t> step() const override { return next_.step(); }
    void add_steps(std::vector<std::size_t>& steps) const override { next_.add_steps(steps); }
    /// After the last pipeline.
    [[nodiscard]] Result<void> finish();

  private:
    class LimitSink;
    using Chunks = std::vector<DataChunk>;

    /// Waits until this morsel is the first one that is not at an end.
    [[nodiscard]] Result<void> wait_for_turn(const Worker& worker);
    template <class IsTime>
    [[nodiscard]] Result<void> wait(const Worker& worker, IsTime is_time);
    [[nodiscard]] Result<void> end_morsel(const Worker& worker, Chunks chunks);
    // This needs the lock.
    [[nodiscard]] Result<void> hand_on(Chunks chunks);

    Execution& execution_;
    Stage& next_;
    std::uint64_t first_ = 0; // morsel of the pipeline
    std::uint64_t most_;      // rows that a morsel can give at all
    std::atomic<bool> full_;
    std::atomic<std::uint64_t> front_ = 0; // the first morsel that is not at an end

    std::mutex mutex_; // for everything below
    std::condition_variable moved_;
    RowsLeft& left_;
    std::map<std::uint64_t, Chunks> ready_; // of morsels behind the front that are at an end
    std::optional<WorkerTrace> trace_;
    Worker worker_;
    SinkPtr sink_;
};

} // namespace quarry::exec

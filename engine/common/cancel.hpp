#pragma once

#include "engine/common/error.hpp"

#include <atomic>
#include <cstdint>
#include <memory>

namespace quarry {

/// Stops work that somebody else has started. Copies are the same token.
///
/// All loops that can take long ask `should_stop` every few milliseconds. `cancel` may be
/// called by any thread and by a signal handler, because it only writes a flag.
class CancelToken {
  public:
    CancelToken() : state_(std::make_shared<State>()) {}

    void cancel() const noexcept { state_->cancelled.store(true, std::memory_order_relaxed); }
    /// A token stays cancelled until this is called.
    void reset() const noexcept {
        state_->cancelled.store(false, std::memory_order_relaxed);
        state_->countdown.store(never, std::memory_order_relaxed);
        state_->late.store(0, std::memory_order_relaxed);
    }
    [[nodiscard]] bool is_cancelled() const noexcept {
        return state_->cancelled.load(std::memory_order_relaxed);
    }

    /// Asks `poll` whether to cancel, each time a loop asks. For the browser, where nobody else can
    /// call `cancel` while the only thread works. Not to be changed while work runs.
    void ask(bool (*poll)()) const noexcept { state_->poll = poll; }

    /// The same for a loop that will stop.
    [[nodiscard]] bool should_stop() const noexcept {
        if (state_->poll != nullptr && !is_cancelled() && state_->poll())
            cancel();
        if (state_->countdown.load(std::memory_order_relaxed) != never &&
            state_->countdown.fetch_sub(1, std::memory_order_relaxed) <= 0)
            cancel();
        if (!is_cancelled())
            return false;
        state_->late.fetch_add(1, std::memory_order_relaxed);
        return true;
    }

    /// For tests: the loops may ask this many times before the token is cancelled.
    void cancel_after(std::int64_t questions) const noexcept {
        state_->countdown.store(questions, std::memory_order_relaxed);
    }
    /// For tests: how often a loop asked and was told to stop. Every worker should ask only once.
    [[nodiscard]] std::uint64_t late_questions() const noexcept {
        return state_->late.load(std::memory_order_relaxed);
    }
    /// For tests: how many questions are left, after `cancel_after`.
    [[nodiscard]] std::int64_t questions_left() const noexcept {
        return state_->countdown.load(std::memory_order_relaxed);
    }

  private:
    static constexpr std::int64_t never = INT64_MAX;

    struct State {
        std::atomic<bool> cancelled = false;
        std::atomic<std::int64_t> countdown = never;
        std::atomic<std::uint64_t> late = 0;
        bool (*poll)() = nullptr;
    };
    static_assert(std::atomic<bool>::is_always_lock_free);

    std::shared_ptr<State> state_;
};

/// The error of work that was cancelled.
[[nodiscard]] inline std::unexpected<Error> cancelled() {
    return fail(ErrorCode::cancelled, "the query was cancelled");
}

} // namespace quarry

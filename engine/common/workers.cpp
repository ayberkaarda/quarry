#include "engine/common/workers.hpp"

#include "engine/common/guard.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

namespace quarry {

namespace {

/// What one caller of `run` wants to be done. It lives on the stack of the caller.
struct Job {
    const std::function<void(std::size_t)>* work;
    std::size_t next;
    std::size_t end;
    std::size_t running = 0;
    Job* later = nullptr; // the next one in the list, which so needs no memory of its own
};

} // namespace

struct Workers::State {
    std::mutex mutex; // for everything below
    std::condition_variable wake;
    std::condition_variable finished;
    Job* jobs = nullptr; // that have calls which nobody has begun
    bool stop = false;
    std::vector<std::thread> threads;

    void remove(Job& job) {
        for (Job** place = &jobs; *place != nullptr; place = &(*place)->later) {
            if (*place == &job) {
                *place = job.later;
                return;
            }
        }
    }
    void serve() {
        std::unique_lock lock(mutex);
        while (true) {
            wake.wait(lock, [this] { return stop || jobs != nullptr; });
            if (stop)
                return;
            Job& job = *jobs;
            const std::size_t number = job.next++;
            if (job.next == job.end)
                jobs = job.later;
            ++job.running;
            lock.unlock();
            (*job.work)(number);
            lock.lock();
            --job.running;
            if (job.running == 0)
                finished.notify_all();
        }
    }
};

/// The thread that frees memory. It is started when there is something to free.
class Workers::Cleaner {
  public:
    Cleaner() = default;
    ~Cleaner() {
        {
            const std::scoped_lock lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable())
            thread_.join();
    }
    Cleaner(const Cleaner&) = delete;
    Cleaner(Cleaner&&) = delete;
    Cleaner& operator=(const Cleaner&) = delete;
    Cleaner& operator=(Cleaner&&) = delete;

    /// Gives the item back if there is no thread for it.
    std::unique_ptr<Discarded> add(std::unique_ptr<Discarded> item) noexcept {
        try {
            const std::scoped_lock lock(mutex_);
            if (!thread_.joinable())
                thread_ = std::thread([this] { serve(); });
            waiting_bytes_ += item->bytes;
            ++given_;
            Discarded* const last = item.get();
            (last_ == nullptr ? first_ : last_->later) = std::move(item);
            last_ = last;
        } catch (const std::exception&) {
            return item;
        }
        wake_.notify_all();
        return nullptr;
    }
    [[nodiscard]] Result<void> wait(const CancelToken& cancel) {
        // A token can be cancelled by a signal, which wakes nobody.
        static constexpr std::chrono::milliseconds before_check{5};
        std::unique_lock lock(mutex_);
        const std::uint64_t all = given_;
        while (freed_ < all) {
            if (cancel.is_cancelled())
                return cancelled();
            progress_.wait_for(lock, before_check);
        }
        return {};
    }
    [[nodiscard]] std::uint64_t bytes() {
        const std::scoped_lock lock(mutex_);
        return waiting_bytes_;
    }
    void hold(bool hold) {
        {
            const std::scoped_lock lock(mutex_);
            hold_ = hold;
        }
        wake_.notify_all();
    }

  private:
    void serve() {
        std::unique_lock lock(mutex_);
        while (true) {
            wake_.wait(lock, [this] { return stop_ || (first_ != nullptr && !hold_); });
            if (first_ == nullptr)
                return;
            std::unique_ptr<Discarded> item = std::move(first_);
            first_ = std::move(item->later);
            if (first_ == nullptr)
                last_ = nullptr;
            const std::uint64_t bytes = item->bytes;
            lock.unlock();
            item.reset();
            lock.lock();
            waiting_bytes_ -= bytes;
            ++freed_;
            progress_.notify_all();
        }
    }

    std::mutex mutex_; // for everything below
    std::condition_variable wake_;
    std::condition_variable progress_;
    std::unique_ptr<Discarded> first_;
    Discarded* last_ = nullptr;
    std::uint64_t given_ = 0; // items so far
    std::uint64_t freed_ = 0;
    std::uint64_t waiting_bytes_ = 0;
    bool hold_ = false;
    bool stop_ = false;
    std::thread thread_;
};

void Workers::discard(std::unique_ptr<Discarded> item) noexcept { item = cleaner_->add(std::move(item)); }

Result<void> Workers::wait_for_discarded(const CancelToken& cancel) const { return cleaner_->wait(cancel); }

std::uint64_t Workers::discarded_bytes() const { return cleaner_->bytes(); }

void Workers::hold_discarded(bool hold) { cleaner_->hold(hold); }

bool Workers::has_threads() {
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
    return false;
#else
    return true;
#endif
}

Workers::Workers(std::size_t count)
    : count_(1), state_(std::make_unique<State>()), cleaner_(std::make_unique<Cleaner>()) {
    if (has_threads())
        count_ = count != 0 ? count : std::max<std::size_t>(std::thread::hardware_concurrency(), 1);
}

Workers::~Workers() {
    {
        const std::scoped_lock lock(state_->mutex);
        state_->stop = true;
    }
    state_->wake.notify_all();
    for (std::thread& thread : state_->threads)
        thread.join();
}

void Workers::run(std::size_t count, const std::function<void(std::size_t)>& work) {
    count = std::min(count, count_);
    if (count <= 1) {
        work(0);
        return;
    }
    Job job{.work = &work, .next = 1, .end = count};
    {
        const std::scoped_lock lock(state_->mutex);
        try {
            state_->threads.reserve(count_ - 1);
            while (state_->threads.size() + 1 < count)
                state_->threads.emplace_back([state = state_.get()] { state->serve(); });
        } catch (const std::exception&) {
            // The system gives no more threads or memory. The ones that are there do the work.
            job.end = std::min(count, state_->threads.size() + 1);
        }
        if (job.next < job.end) {
            job.later = state_->jobs;
            state_->jobs = &job;
        }
    }
    if (job.end > 2)
        state_->wake.notify_all();
    else
        state_->wake.notify_one();
    work(0);
    std::unique_lock lock(state_->mutex);
    state_->remove(job);
    state_->finished.wait(lock, [&] { return job.running == 0; });
}

Result<void> run_tasks(Workers* workers, std::size_t count,
                       const std::function<Result<void>(std::size_t)>& task) {
    std::atomic<std::size_t> next = 0;
    std::atomic<std::size_t> last = count;
    std::mutex mutex; // for the error
    std::optional<Error> error;
    const auto work = [&](std::size_t /*number*/) {
        while (true) {
            const std::size_t index = next.fetch_add(1, std::memory_order_relaxed);
            if (index >= last.load(std::memory_order_relaxed))
                return;
            auto done = guarded([&] { return task(index); });
            if (done)
                continue;
            const std::scoped_lock lock(mutex);
            if (index >= last.load(std::memory_order_relaxed))
                return;
            last.store(index, std::memory_order_relaxed);
            error = std::move(done.error());
        }
    };
    if (workers == nullptr || count <= 1)
        work(0);
    else
        workers->run(count, work);
    if (error)
        return std::unexpected(std::move(*error));
    return {};
}

} // namespace quarry

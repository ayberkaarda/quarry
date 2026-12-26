#include "engine/common/workers.hpp"

#include <algorithm>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <thread>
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

bool Workers::has_threads() {
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
    return false;
#else
    return true;
#endif
}

Workers::Workers(std::size_t count) : count_(1), state_(std::make_unique<State>()) {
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

} // namespace quarry

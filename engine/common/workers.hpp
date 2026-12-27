#pragma once

#include "engine/common/cancel.hpp"
#include "engine/common/error.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <new>
#include <utility>

namespace quarry {

/// Threads that wait for work. Several callers may use them at once.
///
/// Another thread frees large memory that nobody needs any more. The system takes about 0.1 ms for
/// each MB, and whoever has cancelled a query does not want to wait for that. Nothing of it is
/// left after the destructor.
class Workers {
  public:
    /// The caller of `run` is one of them, so there is one thread less than this. Zero means
    /// as many as the processor has. They are started when they are needed.
    explicit Workers(std::size_t count = 0);
    ~Workers();
    Workers(const Workers&) = delete;
    Workers(Workers&&) = delete;
    Workers& operator=(const Workers&) = delete;
    Workers& operator=(Workers&&) = delete;

    [[nodiscard]] std::size_t count() const { return count_; }

    /// Calls `work` with 0 in this thread, and with 1, 2 and so on up to `count` - 1 in others
    /// that have nothing to do. Returns when all calls that have begun are at an end. If no
    /// thread was free before this one was done, a call is left out. So the calls have to
    /// share their work, and the first one alone has to be able to do all of it.
    void run(std::size_t count, const std::function<void(std::size_t)>& work);

    /// Destroys a value of about this many bytes later. Nobody else may need what it points to. It is
    /// destroyed now if it is small, or if there is no thread that could do it.
    template <class T>
    void discard(T value, std::uint64_t bytes) noexcept {
        if (bytes < worth_it || !has_threads())
            return;
        if (std::unique_ptr<Discarded> item{new (std::nothrow) DiscardedValue<T>(std::move(value))}) {
            item->bytes = bytes;
            discard(std::move(item));
        }
    }
    /// Freeing less takes no longer than handing it over.
    static constexpr std::uint64_t worth_it = 4'096;
    /// Waits until everything is free that was discarded before this call. An error means that the
    /// token was cancelled in the meantime.
    [[nodiscard]] Result<void> wait_for_discarded(const CancelToken& cancel) const;
    /// The bytes that are not free yet.
    [[nodiscard]] std::uint64_t discarded_bytes() const;
    /// For tests: from now on nothing is freed, until it is called with false.
    void hold_discarded(bool hold);

    /// Whether this system can start threads. The browser cannot.
    [[nodiscard]] static bool has_threads();

  private:
    struct Discarded {
        Discarded() = default;
        Discarded(const Discarded&) = delete;
        Discarded(Discarded&&) = delete;
        Discarded& operator=(const Discarded&) = delete;
        Discarded& operator=(Discarded&&) = delete;
        virtual ~Discarded() = default;

        std::uint64_t bytes = 0;
        std::unique_ptr<Discarded> later; // the next one in the list
    };
    template <class T>
    struct DiscardedValue : Discarded {
        explicit DiscardedValue(T given) noexcept : value(std::move(given)) {}
        T value;
    };
    void discard(std::unique_ptr<Discarded> item) noexcept;

    struct State;
    class Cleaner;
    std::size_t count_;
    std::unique_ptr<State> state_;
    std::unique_ptr<Cleaner> cleaner_;
};

/// The same if there may be no workers.
template <class T>
void discard(Workers* workers, T value, std::uint64_t bytes) noexcept {
    if (workers != nullptr)
        workers->discard(std::move(value), bytes);
}

/// Discards a variable at the end of its scope, which an error or a cancelled token can bring early.
template <class T>
class DiscardAtEnd {
  public:
    DiscardAtEnd(Workers* workers, T& value, std::uint64_t bytes)
        : workers_(workers), value_(&value), bytes_(bytes) {}
    ~DiscardAtEnd() {
        if (value_ != nullptr)
            discard(workers_, std::move(*value_), bytes_);
    }
    DiscardAtEnd(const DiscardAtEnd&) = delete;
    DiscardAtEnd(DiscardAtEnd&&) = delete;
    DiscardAtEnd& operator=(const DiscardAtEnd&) = delete;
    DiscardAtEnd& operator=(DiscardAtEnd&&) = delete;

    /// Somebody still needs the value.
    void keep() { value_ = nullptr; }

  private:
    Workers* workers_;
    T* value_;
    std::uint64_t bytes_;
};

/// Calls `task` with the numbers from 0 to `count` - 1, each once, by many workers, or by this
/// thread if there are none. Of several errors it gives the one with the smallest number, and
/// after an error it begins no task with a larger one.
[[nodiscard]] Result<void> run_tasks(Workers* workers, std::size_t count,
                                     const std::function<Result<void>(std::size_t)>& task);

/// Who does something that is no query, and how it can be stopped.
struct WorkOptions {
    Workers* workers = nullptr; // without them everything runs in the thread of the caller
    CancelToken cancel{};

    [[nodiscard]] std::size_t threads() const { return workers == nullptr ? 1 : workers->count(); }
    [[nodiscard]] Result<void> check() const {
        if (cancel.should_stop())
            return cancelled();
        return {};
    }
};

} // namespace quarry

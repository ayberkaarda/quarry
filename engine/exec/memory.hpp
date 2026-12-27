#pragma once

#include "engine/common/cancel.hpp"
#include "engine/common/error.hpp"
#include "engine/common/workers.hpp"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/// The memory that joins, aggregates and sorts keep. They ask before they take it, so a
/// limit is never passed. docs/internals/execution.md says what is not counted.
namespace quarry::exec {

class OperatorMemory;

/// Whether a query is given up, because it was cancelled or has an error. Then all that it holds
/// is freed later by the workers, so that nobody has to wait for that. It stays counted in the
/// budget, because the query takes nothing more, and the next query waits until it is free.
class GivenUp {
  public:
    GivenUp(Workers* workers, CancelToken cancel) : workers_(workers), cancel_(std::move(cancel)) {}

    /// After an error, when no worker does anything for the query any more.
    void set() { failed_.store(true, std::memory_order_relaxed); }
    explicit operator bool() const {
        // Without threads there is no later.
        return Workers::has_threads() && workers_ != nullptr &&
               (failed_.load(std::memory_order_relaxed) || cancel_.is_cancelled());
    }
    [[nodiscard]] Workers* workers() const { return workers_; }

  private:
    Workers* workers_;
    CancelToken cancel_;
    std::atomic<bool> failed_ = false;
};

/// The memory of one query. Every operator is promised a part of it, which the others
/// leave alone. So an operator that begins late has enough to move its rows to a file.
class MemoryBudget {
  public:
    /// Without a limit the memory is only counted. `operators` is how many of them will come.
    MemoryBudget(std::uint64_t limit, std::size_t operators, const GivenUp* given_up = nullptr)
        : MemoryBudget(limit, operators, 2 * std::uint64_t{operators} + 1, limit, given_up) {}
    /// A part of the memory of an operator, all of which is promised to another one.
    MemoryBudget(std::uint64_t bytes, const OperatorMemory& whole);

    [[nodiscard]] bool is_limited() const { return limit_ != 0; }
    [[nodiscard]] std::uint64_t limit() const { return whole_; }
    /// What every operator certainly gets.
    [[nodiscard]] std::uint64_t promise() const { return promise_; }
    /// A limit with which no operator fails that has rows of up to `row` bytes with their texts, whatever
    /// the number of threads. docs/internals/execution.md says why.
    [[nodiscard]] std::uint64_t enough_for(std::uint64_t row) const { return shares_ * (65'536 + 4 * row); }
    /// What is in use now, by all operators.
    [[nodiscard]] std::uint64_t used() const {
        const std::scoped_lock lock(mutex_);
        return used_;
    }

  private:
    friend class OperatorMemory;

    MemoryBudget(std::uint64_t limit, std::size_t operators, std::uint64_t shares, std::uint64_t whole,
                 const GivenUp* given_up)
        : given_up_(given_up), limit_(limit), whole_(whole), promise_(limit / shares), shares_(shares),
          to_come_(operators), promised_(promise_ * operators) {}

    const GivenUp* given_up_;
    std::uint64_t limit_;
    std::uint64_t whole_;
    std::uint64_t promise_;
    std::uint64_t shares_;     // of the whole limit, one of which is promised to each operator
    mutable std::mutex mutex_; // for everything below and for all operators
    std::size_t to_come_;
    std::uint64_t used_ = 0;
    std::uint64_t promised_; // and not used yet, also to those that will come
};

/// The part of one operator. For all threads.
class OperatorMemory {
  public:
    /// `name` is for messages, as in "GROUP BY". `other` does a part of the same step, so both have
    /// one peak.
    OperatorMemory(MemoryBudget& budget, std::string_view name, const OperatorMemory* other = nullptr);
    ~OperatorMemory();
    OperatorMemory(const OperatorMemory&) = delete;
    OperatorMemory(OperatorMemory&&) = delete;
    OperatorMemory& operator=(const OperatorMemory&) = delete;
    OperatorMemory& operator=(OperatorMemory&&) = delete;

    [[nodiscard]] bool is_limited() const { return budget_.is_limited(); }
    [[nodiscard]] const std::string& name() const { return name_; }
    [[nodiscard]] std::uint64_t limit() const { return budget_.limit(); }
    /// What it certainly gets.
    [[nodiscard]] std::uint64_t promise() const { return promise_; }
    /// False if the limit does not allow it. Nobody waits for memory here.
    [[nodiscard]] bool take(std::uint64_t bytes);
    void give_back(std::uint64_t bytes);
    /// The same if it is not free yet, because the query is given up. Nobody gets it.
    void leave(std::uint64_t bytes);
    /// Null if nobody can give the query up.
    [[nodiscard]] const GivenUp* given_up() const { return budget_.given_up_; }
    /// How much `take` would give now.
    [[nodiscard]] std::uint64_t available() const;
    /// What it has now.
    [[nodiscard]] std::uint64_t used() const;
    /// The most that the step had at once.
    [[nodiscard]] std::uint64_t peak() const;
    [[nodiscard]] std::uint64_t enough_for(std::uint64_t row) const { return budget_.enough_for(row); }
    /// The error if even a file does not help.
    [[nodiscard]] std::unexpected<Error> too_small(std::uint64_t needed) const;
    /// The error if there is no place for files. Then nobody knows how much would have been enough.
    [[nodiscard]] std::unexpected<Error> no_files() const;

  private:
    friend class MemoryBudget;

    struct Step {
        std::uint64_t used = 0;
        std::uint64_t peak = 0;
    };

    [[nodiscard]] std::uint64_t free_for_this() const; // needs the lock

    MemoryBudget& budget_;
    std::string name_;
    std::uint64_t promise_ = 0;
    std::uint64_t used_ = 0;
    std::uint64_t left_ = 0; // of that
    std::shared_ptr<Step> step_;
};

/// Memory that something holds, given back at its end.
class MemoryClaim {
  public:
    MemoryClaim() = default;
    explicit MemoryClaim(OperatorMemory& memory) : memory_(&memory) {}
    MemoryClaim(MemoryClaim&& other) noexcept
        : memory_(std::exchange(other.memory_, nullptr)), bytes_(std::exchange(other.bytes_, 0)) {}
    MemoryClaim& operator=(MemoryClaim&& other) noexcept {
        std::swap(memory_, other.memory_);
        std::swap(bytes_, other.bytes_);
        return *this;
    }
    MemoryClaim(const MemoryClaim&) = delete;
    MemoryClaim& operator=(const MemoryClaim&) = delete;
    ~MemoryClaim() { clear(); }

    [[nodiscard]] bool grow(std::uint64_t bytes) {
        if (bytes != 0 && !memory_->take(bytes))
            return false;
        bytes_ += bytes;
        return true;
    }
    void shrink(std::uint64_t bytes) {
        if (memory_ != nullptr && bytes != 0)
            memory_->give_back(bytes);
        bytes_ -= bytes;
    }
    void clear() { shrink(bytes_); }
    /// Destroys what has the memory, and gives the memory back. If the query is given up, the
    /// workers do it later.
    template <class T>
    void free(T value) noexcept {
        if (memory_ == nullptr)
            return; // it was moved away, and the value with it
        const GivenUp* const given_up = memory_->given_up();
        if (given_up != nullptr && *given_up && bytes_ >= Workers::worth_it) {
            given_up->workers()->discard(std::move(value), bytes_);
            leave();
            return;
        }
        static_cast<void>(T(std::move(value))); // before somebody else may take its memory
        clear();
    }
    /// See `OperatorMemory::leave`.
    void leave() {
        if (memory_ != nullptr && bytes_ != 0)
            memory_->leave(bytes_);
        bytes_ = 0;
    }
    [[nodiscard]] std::uint64_t bytes() const { return bytes_; }

  private:
    OperatorMemory* memory_ = nullptr;
    std::uint64_t bytes_ = 0;
};

/// A value and its memory, which `claim` has to take before the value does.
template <class T>
struct Claimed {
    explicit Claimed(OperatorMemory& memory) : claim(memory) {}
    ~Claimed() { claim.free(std::move(value)); }
    Claimed(const Claimed&) = delete;
    Claimed(Claimed&&) = delete;
    Claimed& operator=(const Claimed&) = delete;
    Claimed& operator=(Claimed&&) = delete;

    T value;
    MemoryClaim claim;
};

/// Memory of one worker for the rows that go to a file at once, because there is no room for them. No
/// budget knows of it. So whoever uses it takes at most `rows` rows with `bytes` bytes of texts, or one row,
/// and writes them before the next ones. Only an aggregate that puts groups together keeps up to twice as
/// much.
class PassingMemory {
  public:
    static constexpr std::size_t rows = 256;
    static constexpr std::size_t bytes = std::size_t{64} * 1'024;

    explicit PassingMemory(std::string_view name) : memory_(budget_, name) {}
    [[nodiscard]] OperatorMemory& memory() { return memory_; }

    /// Calls `function` with the first row and the number of rows of each part.
    template <class Function>
    [[nodiscard]] static Result<void>
    for_each_part(std::size_t count, std::span<const std::size_t> text_bytes, Function&& function) {
        for (std::size_t begin = 0, end = 0; begin < count; begin = end) {
            std::size_t texts = 0;
            do {
                texts += text_bytes.empty() ? 0 : text_bytes[end];
                ++end;
            } while (end < count && end - begin < rows &&
                     (text_bytes.empty() || texts + text_bytes[end] <= bytes));
            QUARRY_CHECK(function(begin, end - begin));
        }
        return {};
    }

  private:
    MemoryBudget budget_{0, 0};
    OperatorMemory memory_;
};

/// A part of the memory of an operator for one worker, taken all at once. So workers that
/// look at partitions at the same time cannot take the memory away that another one needs to
/// go on. Without a limit it is the memory of the operator.
class Workspace {
  public:
    Workspace(OperatorMemory& whole, std::uint64_t bytes);
    ~Workspace();
    Workspace(const Workspace&) = delete;
    Workspace(Workspace&&) = delete;
    Workspace& operator=(const Workspace&) = delete;
    Workspace& operator=(Workspace&&) = delete;
    [[nodiscard]] OperatorMemory& memory() { return part_ ? *part_ : whole_; }
    /// Gives it back, when nothing of it is in use any more.
    void release();

    /// One for each worker, as many as can have what the largest partition needs. If there is not even
    /// enough for one, that one gets all that is left.
    [[nodiscard]] static std::vector<std::unique_ptr<Workspace>>
    for_workers(OperatorMemory& whole, std::uint64_t largest, std::size_t most_workers);

  private:
    OperatorMemory& whole_;
    MemoryClaim claim_;
    std::optional<MemoryBudget> budget_;
    std::optional<OperatorMemory> part_;
};

/// 262144 as "256 KB".
[[nodiscard]] std::string size_text(std::uint64_t bytes);

} // namespace quarry::exec

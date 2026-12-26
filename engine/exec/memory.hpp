#pragma once

#include "engine/common/error.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/// The memory that joins, aggregates and sorts keep. They ask before they take it, so a
/// limit is never passed. docs/internals/execution.md says what is not counted.
namespace quarry::exec {

class OperatorMemory;

/// The memory of one query. Every operator is promised a part of it, which the others
/// leave alone. So an operator that begins late has enough to move its rows to a file.
class MemoryBudget {
  public:
    /// Without a limit the memory is only counted. `operators` is how many of them will come.
    MemoryBudget(std::uint64_t limit, std::size_t operators) : MemoryBudget(limit, operators, limit) {}
    /// `whole` is the limit that messages name, if this one is only a part of it.
    MemoryBudget(std::uint64_t limit, std::size_t operators, std::uint64_t whole)
        : limit_(limit), whole_(whole), promise_(limit / (2 * std::uint64_t{operators} + 1)),
          to_come_(operators), promised_(promise_ * operators) {}

    [[nodiscard]] bool is_limited() const { return limit_ != 0; }
    [[nodiscard]] std::uint64_t limit() const { return whole_; }
    /// What every operator certainly gets.
    [[nodiscard]] std::uint64_t promise() const { return promise_; }
    /// What is in use now, by all operators.
    [[nodiscard]] std::uint64_t used() const {
        const std::scoped_lock lock(mutex_);
        return used_;
    }

  private:
    friend class OperatorMemory;

    std::uint64_t limit_;
    std::uint64_t whole_;
    std::uint64_t promise_;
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
    /// How many workers have enough of that for themselves. With a very small limit few of them get
    /// on, and many would only take the room from each other.
    [[nodiscard]] std::size_t most_workers() const {
        static constexpr std::uint64_t enough = std::uint64_t{4} * 1'024;
        return is_limited() ? static_cast<std::size_t>(std::max<std::uint64_t>(promise_ / enough, 1))
                            : SIZE_MAX;
    }
    /// False if the limit does not allow it. Nobody waits for memory here.
    [[nodiscard]] bool take(std::uint64_t bytes);
    void give_back(std::uint64_t bytes);
    /// How much `take` would give now.
    [[nodiscard]] std::uint64_t available() const;
    /// What it has now.
    [[nodiscard]] std::uint64_t used() const;
    /// The most that the step had at once.
    [[nodiscard]] std::uint64_t peak() const;
    /// The error if even a file does not help.
    [[nodiscard]] std::unexpected<Error> too_small(std::uint64_t needed) const;

  private:
    struct Step {
        std::uint64_t used = 0;
        std::uint64_t peak = 0;
    };

    [[nodiscard]] std::uint64_t free_for_this() const; // needs the lock

    MemoryBudget& budget_;
    std::string name_;
    std::uint64_t promise_ = 0;
    std::uint64_t used_ = 0;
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
        if (bytes != 0)
            memory_->give_back(bytes);
        bytes_ -= bytes;
    }
    void clear() { shrink(bytes_); }
    [[nodiscard]] std::uint64_t bytes() const { return bytes_; }

  private:
    OperatorMemory* memory_ = nullptr;
    std::uint64_t bytes_ = 0;
};

/// A part of the memory of an operator for one worker, taken all at once. So workers that
/// look at partitions at the same time cannot take the memory away that another one needs to
/// go on. Without a limit it is the memory of the operator.
class Workspace {
  public:
    Workspace(OperatorMemory& whole, std::uint64_t bytes);
    [[nodiscard]] OperatorMemory& memory() { return part_ ? *part_ : whole_; }
    /// Gives it back, when nothing of it is in use any more.
    void release() { claim_.clear(); }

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

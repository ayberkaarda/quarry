#pragma once

#include "engine/common/column.hpp"
#include "engine/exec/pipeline.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

/// What comes behind the last step of a plan.
namespace quarry::exec {

/// Keeps all rows in the order of the morsels.
class CollectStage : public Stage {
  public:
    /// More than `most` rows are an error.
    CollectStage(std::vector<Type> types, std::size_t most, WorkOptions work = {})
        : types_(std::move(types)), most_(most), work_(std::move(work)) {}
    ~CollectStage() override;

    [[nodiscard]] Result<SinkPtr> open(Worker& worker) override;
    /// After the last pipeline: puts the rows of all workers together.
    [[nodiscard]] Result<void> finish();

    [[nodiscard]] std::size_t rows() const { return rows_.load(std::memory_order_relaxed); }
    [[nodiscard]] const std::vector<std::shared_ptr<const Column>>& columns() const { return columns_; }

  private:
    class CollectSink;
    /// Neighbouring morsels of one worker.
    struct Part {
        std::uint64_t morsel = 0;
        std::vector<Column> columns;
    };

    /// Rows that nobody wants after an error. Without one they have moved on already.
    template <class T>
    void discard(std::vector<T> values) const noexcept {
        if (!values.empty())
            quarry::discard(work_.workers, std::move(values),
                            std::uint64_t{rows()} * types_.size() * sizeof(std::uint64_t));
    }

    std::vector<Type> types_;
    std::size_t most_;
    WorkOptions work_;
    std::atomic<std::size_t> rows_ = 0;
    std::vector<std::shared_ptr<const Column>> columns_;
    bool is_done_ = false;
    std::mutex mutex_; // for the parts
    std::vector<Part> parts_;
};

/// Forgets the rows.
class DiscardStage : public Stage {
  public:
    [[nodiscard]] Result<SinkPtr> open(Worker& worker) override;
};

} // namespace quarry::exec

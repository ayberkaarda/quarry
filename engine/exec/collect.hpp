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
    CollectStage(std::vector<Type> types, std::size_t most) : types_(std::move(types)), most_(most) {}

    [[nodiscard]] Result<SinkPtr> open(Worker& worker) override;
    /// After the last pipeline: puts the rows of all workers together.
    [[nodiscard]] Result<void> finish(const WorkOptions& work);

    [[nodiscard]] std::size_t rows() const { return rows_.load(std::memory_order_relaxed); }
    [[nodiscard]] const std::vector<std::shared_ptr<const Column>>& columns() const { return columns_; }

  private:
    class CollectSink;
    /// Neighbouring morsels of one worker.
    struct Part {
        std::uint64_t morsel = 0;
        std::vector<Column> columns;
    };

    std::vector<Type> types_;
    std::size_t most_;
    std::atomic<std::size_t> rows_ = 0;
    std::vector<std::shared_ptr<const Column>> columns_;
    std::mutex mutex_; // for the parts
    std::vector<Part> parts_;
};

/// Forgets the rows.
class DiscardStage : public Stage {
  public:
    [[nodiscard]] Result<SinkPtr> open(Worker& worker) override;
};

} // namespace quarry::exec

#include "engine/exec/collect.hpp"

#include <algorithm>
#include <format>
#include <utility>

namespace quarry::exec {

class CollectStage::CollectSink : public Sink {
  public:
    CollectSink(CollectStage& stage, const Worker& worker) : stage_(stage), worker_(worker) {}
    ~CollectSink() override { stage_.discard(std::move(parts_)); }
    CollectSink(const CollectSink&) = delete;
    CollectSink(CollectSink&&) = delete;
    CollectSink& operator=(const CollectSink&) = delete;
    CollectSink& operator=(CollectSink&&) = delete;

    Result<void> push(DataChunk chunk) override {
        const std::size_t count = chunk.selection.count();
        if (count == 0)
            return {};
        if (stage_.rows_.fetch_add(count, std::memory_order_relaxed) + count > stage_.most_) {
            return fail(ErrorCode::limit,
                        std::format("the result has more than {} rows and was stopped", stage_.most_),
                        "use LIMIT, or write the result to a table with CREATE TABLE AS");
        }
        // Rows of the next morsel only go into the same columns if nobody else has one in between.
        if (parts_.empty() || worker_.morsel() > last_ + 1) {
            Part& part = parts_.emplace_back();
            part.morsel = worker_.morsel();
            part.columns.reserve(stage_.types_.size());
            for (const Type& type : stage_.types_)
                part.columns.emplace_back(type);
        }
        last_ = worker_.morsel();
        for (std::size_t index = 0; index < chunk.columns.size(); ++index)
            parts_.back().columns[index].append(chunk.columns[index], chunk.selection);
        return {};
    }
    Result<void> finish() override {
        const std::scoped_lock lock(stage_.mutex_);
        std::ranges::move(parts_, std::back_inserter(stage_.parts_));
        parts_.clear();
        return {};
    }

  private:
    CollectStage& stage_;
    const Worker& worker_;
    std::uint64_t last_ = 0; // the morsel of the last chunk
    std::vector<Part> parts_;
};

Result<SinkPtr> CollectStage::open(Worker& worker) { return std::make_unique<CollectSink>(*this, worker); }

CollectStage::~CollectStage() {
    discard(std::move(parts_));
    if (!is_done_)
        discard(std::move(columns_));
}

Result<void> CollectStage::finish() {
    std::ranges::sort(parts_, {}, &Part::morsel);
    columns_.resize(types_.size());
    QUARRY_CHECK(run_tasks(work_.workers, types_.size(), [&](std::size_t index) -> Result<void> {
        if (parts_.size() == 1) {
            columns_[index] = std::make_shared<Column>(std::move(parts_[0].columns[index]));
            return {};
        }
        const auto column = std::make_shared<Column>(types_[index]);
        columns_[index] = column; // the destructor takes care of it if this is cancelled
        column->reserve(rows());
        for (Part& part : parts_) {
            QUARRY_CHECK(work_.check());
            column->append(std::move(part.columns[index]));
        }
        return {};
    }));
    parts_.clear();
    is_done_ = true;
    return {};
}

Result<SinkPtr> DiscardStage::open(Worker& /*worker*/) {
    class DiscardSink : public Sink {
      public:
        Result<void> push(DataChunk /*chunk*/) override { return {}; }
    };
    return std::make_unique<DiscardSink>();
}

} // namespace quarry::exec

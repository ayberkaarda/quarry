#pragma once

#include "engine/exec/pipeline.hpp"
#include "engine/storage/spill.hpp"

#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace quarry::exec {

/// The files of one step. Writes to one file wait for each other in the system, so every worker
/// that writes has its own. They stay until the end of the step, because its rows are in them.
class SpillPool {
  public:
    explicit SpillPool(const Execution& execution) : execution_(execution) {}

    /// A file into which nobody else writes before `give_back`.
    [[nodiscard]] Result<storage::SpillFile*> take();
    void give_back(storage::SpillFile* file);
    /// What was written to all of them.
    [[nodiscard]] std::uint64_t bytes() const;

  private:
    const Execution& execution_;
    mutable std::mutex mutex_; // for everything below
    std::vector<std::unique_ptr<storage::SpillFile>> files_;
    std::vector<storage::SpillFile*> free_;
};

} // namespace quarry::exec

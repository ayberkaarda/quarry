#pragma once

#include "engine/exec/memory.hpp"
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
    /// `memory` is what the rows have no room in.
    SpillPool(const Execution& execution, const OperatorMemory& memory)
        : execution_(execution), memory_(memory) {}

    /// A file into which nobody else writes before `give_back`. An error if there can be none.
    [[nodiscard]] Result<storage::SpillFile*> take();
    void give_back(storage::SpillFile* file);
    /// What was written to all of them.
    [[nodiscard]] std::uint64_t bytes() const;

  private:
    const Execution& execution_;
    const OperatorMemory& memory_;
    mutable std::mutex mutex_; // for everything below
    std::vector<std::unique_ptr<storage::SpillFile>> files_;
    std::vector<storage::SpillFile*> free_;
};

} // namespace quarry::exec

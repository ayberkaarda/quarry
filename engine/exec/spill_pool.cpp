#include "engine/exec/spill_pool.hpp"

#include <utility>

namespace quarry::exec {

Result<storage::SpillFile*> SpillPool::take() {
    const std::scoped_lock lock(mutex_);
    if (free_.empty()) {
        free_.reserve(files_.size() + 1); // so that it can be given back in any case
        const auto& files = execution_.options().spill_files;
        if (files == nullptr)
            return memory_.no_files();
        QUARRY_TRY(file, files->create());
        files_.push_back(std::move(file));
        return files_.back().get();
    }
    storage::SpillFile* const file = free_.back();
    free_.pop_back();
    return file;
}

void SpillPool::give_back(storage::SpillFile* file) {
    const std::scoped_lock lock(mutex_);
    free_.push_back(file);
}

std::uint64_t SpillPool::bytes() const {
    const std::scoped_lock lock(mutex_);
    std::uint64_t bytes = 0;
    for (const auto& file : files_)
        bytes += file->size();
    return bytes;
}

} // namespace quarry::exec

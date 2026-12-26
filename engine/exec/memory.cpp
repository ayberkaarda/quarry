#include "engine/exec/memory.hpp"

#include <algorithm>
#include <format>

namespace quarry::exec {

OperatorMemory::OperatorMemory(MemoryBudget& budget, std::string_view name) : budget_(budget), name_(name) {
    const std::scoped_lock lock(budget_.mutex_);
    if (budget_.to_come_ == 0)
        return;
    --budget_.to_come_;
    promise_ = budget_.promise_;
}

OperatorMemory::~OperatorMemory() {
    const std::scoped_lock lock(budget_.mutex_);
    // Everybody else may have what was promised to this one.
    budget_.promised_ -= promise_ - std::min(promise_, used_);
    budget_.used_ -= used_;
}

std::uint64_t OperatorMemory::free_for_this() const {
    const std::uint64_t own = promise_ - std::min(promise_, used_);
    return budget_.limit_ - budget_.used_ - (budget_.promised_ - own);
}

bool OperatorMemory::take(std::uint64_t bytes) {
    const std::scoped_lock lock(budget_.mutex_);
    if (budget_.is_limited() && bytes > free_for_this())
        return false;
    const std::uint64_t before = std::min(promise_, used_);
    used_ += bytes;
    budget_.used_ += bytes;
    budget_.promised_ -= std::min(promise_, used_) - before;
    peak_ = std::max(peak_, used_);
    return true;
}

void OperatorMemory::give_back(std::uint64_t bytes) {
    const std::scoped_lock lock(budget_.mutex_);
    const std::uint64_t before = std::min(promise_, used_);
    used_ -= bytes;
    budget_.used_ -= bytes;
    budget_.promised_ += before - std::min(promise_, used_);
}

std::uint64_t OperatorMemory::available() const {
    const std::scoped_lock lock(budget_.mutex_);
    return budget_.is_limited() ? free_for_this() : UINT64_MAX / 4;
}

std::uint64_t OperatorMemory::peak() const {
    const std::scoped_lock lock(budget_.mutex_);
    return peak_;
}

std::unexpected<Error> OperatorMemory::too_small(std::uint64_t needed) const {
    return fail(ErrorCode::memory,
                std::format("{} needs {} at once, and only {} of the limit of {} are left for it", name_,
                            size_text(needed), size_text(available()), size_text(limit())),
                "give the query more memory with --memory");
}

Workspace::Workspace(OperatorMemory& whole, std::uint64_t bytes) : whole_(whole), claim_(whole) {
    if (!whole.is_limited())
        return;
    // Somebody else could have taken some of it in the meantime.
    while (!claim_.grow(bytes))
        bytes = std::min(bytes / 2, whole.available());
    budget_.emplace(std::max<std::uint64_t>(bytes, 1), 1, whole.limit());
    part_.emplace(*budget_, whole.name());
}

Workspace::Plan Workspace::plan(const OperatorMemory& whole, std::uint64_t largest,
                                std::size_t most_workers) {
    if (!whole.is_limited())
        return {most_workers, 0};
    const std::uint64_t all = whole.available();
    const std::uint64_t workers =
        std::clamp<std::uint64_t>(all / std::max<std::uint64_t>(largest, 1), 1, most_workers);
    return {static_cast<std::size_t>(workers), all / workers};
}

std::string size_text(std::uint64_t bytes) {
    if (bytes < 10'240)
        return std::format("{} bytes", bytes);
    // Rounded up, so that a limit of this size is enough.
    const std::uint64_t unit = bytes < 10'485'760 ? 1'024 : 1'048'576;
    return std::format("{} {}", (bytes + unit - 1) / unit, unit == 1'024 ? "KB" : "MB");
}

} // namespace quarry::exec

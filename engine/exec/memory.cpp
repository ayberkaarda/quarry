#include "engine/exec/memory.hpp"

#include <algorithm>
#include <format>

namespace quarry::exec {

MemoryBudget::MemoryBudget(std::uint64_t bytes, const OperatorMemory& whole)
    : MemoryBudget(bytes, 1, 1, whole.limit(), whole.given_up()) {
    shares_ = whole.budget_.shares_;
}

OperatorMemory::OperatorMemory(MemoryBudget& budget, std::string_view name, const OperatorMemory* other)
    : budget_(budget), name_(name), step_(other != nullptr ? other->step_ : std::make_shared<Step>()) {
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
    budget_.used_ -= used_ - left_;
    step_->used -= used_;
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
    step_->used += bytes;
    step_->peak = std::max(step_->peak, step_->used);
    return true;
}

void OperatorMemory::give_back(std::uint64_t bytes) {
    const std::scoped_lock lock(budget_.mutex_);
    const std::uint64_t before = std::min(promise_, used_);
    used_ -= bytes;
    step_->used -= bytes;
    budget_.used_ -= bytes;
    budget_.promised_ += before - std::min(promise_, used_);
}

void OperatorMemory::leave(std::uint64_t bytes) {
    const std::scoped_lock lock(budget_.mutex_);
    left_ += bytes;
}

std::uint64_t OperatorMemory::available() const {
    const std::scoped_lock lock(budget_.mutex_);
    return budget_.is_limited() ? free_for_this() : UINT64_MAX / 4;
}

std::uint64_t OperatorMemory::used() const {
    const std::scoped_lock lock(budget_.mutex_);
    return used_;
}
std::uint64_t OperatorMemory::peak() const {
    const std::scoped_lock lock(budget_.mutex_);
    return step_->peak;
}

std::unexpected<Error> OperatorMemory::too_small(std::uint64_t needed) const {
    const std::uint64_t left = available();
    auto error = fail(ErrorCode::memory,
                      std::format("{} needs {} at once, and only {} of the limit of {} are left for it",
                                  name_, size_text(needed), size_text(left), size_text(limit())),
                      std::format("give the query a larger limit; for rows like these {} are enough",
                                  size_text(enough_for(needed))));
    error.error().details = std::make_shared<const ErrorDetails>(
        ErrorDetails{.memory = MemoryNeed{name_, needed, left, limit()}});
    return error;
}

std::unexpected<Error> OperatorMemory::no_files() const {
    const std::uint64_t most = used() + available();
    auto error =
        fail(ErrorCode::memory,
             std::format("{} needs more than the {} that it can have of the limit of {}, and there is no "
                         "place for temporary files",
                         name_, size_text(most), size_text(limit())),
             "give the query a larger limit");
    error.error().details = std::make_shared<const ErrorDetails>(
        ErrorDetails{.memory = MemoryNeed{name_, most + 1, most, limit()}});
    return error;
}

Workspace::Workspace(OperatorMemory& whole, std::uint64_t bytes) : whole_(whole), claim_(whole) {
    if (!whole.is_limited())
        return;
    // Somebody else could have taken some of it in the meantime.
    while (!claim_.grow(bytes))
        bytes = std::min(bytes / 2, whole.available());
    budget_.emplace(std::max<std::uint64_t>(bytes, 1), whole);
    part_.emplace(*budget_, whole.name());
}

Workspace::~Workspace() {
    part_.reset();
    release();
}

void Workspace::release() {
    if (budget_ && budget_->used() > 0)
        claim_.leave(); // the query is given up, and some of it is not free yet
    else
        claim_.clear();
}

std::vector<std::unique_ptr<Workspace>> Workspace::for_workers(OperatorMemory& whole, std::uint64_t largest,
                                                               std::size_t most_workers) {
    const std::uint64_t all = whole.available();
    // A bit more, so that what they need besides the rows never decides how many workers can finish.
    static constexpr std::uint64_t besides = 4'096;
    largest += largest / 4 + besides;
    const std::uint64_t workers =
        whole.is_limited() ? std::clamp<std::uint64_t>(all / largest, 1, most_workers) : most_workers;
    std::vector<std::unique_ptr<Workspace>> spaces;
    spaces.reserve(static_cast<std::size_t>(workers));
    for (std::uint64_t index = 0; index < workers; ++index)
        spaces.push_back(
            std::make_unique<Workspace>(whole, workers == 1 ? std::min(2 * largest, all) : largest));
    return spaces;
}

std::string size_text(std::uint64_t bytes) {
    if (bytes < 10'240)
        return std::format("{} bytes", bytes);
    // Rounded up, so that a limit of this size is enough.
    const std::uint64_t unit = bytes < 10'485'760 ? 1'024 : 1'048'576;
    return std::format("{} {}", (bytes + unit - 1) / unit, unit == 1'024 ? "KB" : "MB");
}

} // namespace quarry::exec

#include "engine/exec/trace.hpp"

namespace quarry::exec {

Tracer::Tracer(const bind::Plan& plan) {
    add(plan);
    steps_.resize(numbers_.size());
}

// NOLINTNEXTLINE(misc-no-recursion)
void Tracer::add(const bind::Plan& plan) {
    numbers_.emplace(&plan, numbers_.size());
    for (const bind::PlanPtr& input : plan.inputs)
        add(*input);
}

StepTrace* Tracer::turn_to(StepTrace* step) {
    const auto now = std::chrono::steady_clock::now();
    if (current_ != nullptr)
        current_->time += now - since_;
    since_ = now;
    return std::exchange(current_, step);
}

} // namespace quarry::exec

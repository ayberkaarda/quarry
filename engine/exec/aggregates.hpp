#pragma once

#include "engine/bind/plan.hpp"
#include "engine/common/column.hpp"

#include <cstdint>
#include <memory>
#include <span>

namespace quarry::exec {

/// The state of one aggregate function for all groups.
class Aggregator {
  public:
    Aggregator() = default;
    Aggregator(const Aggregator&) = delete;
    Aggregator& operator=(const Aggregator&) = delete;
    Aggregator(Aggregator&&) = delete;
    Aggregator& operator=(Aggregator&&) = delete;
    virtual ~Aggregator() = default;

    /// There are now this many groups. It never gets smaller.
    virtual void resize(std::size_t groups) = 0;
    /// `groups` has the group of each selected row. count(*) gets no input.
    [[nodiscard]] virtual Result<void> update(std::span<const std::uint32_t> groups, const Vector& input,
                                              const SelectionVector& selection) = 0;
    /// One value for each group.
    [[nodiscard]] virtual Result<std::shared_ptr<const Column>> finish() = 0;
};

/// `input` is the type of the argument.
[[nodiscard]] std::unique_ptr<Aggregator> make_aggregator(const bind::AggregateCall& call, const Type& input);

} // namespace quarry::exec

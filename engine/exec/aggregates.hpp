#pragma once

#include "engine/bind/plan.hpp"
#include "engine/exec/rows.hpp"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <span>

namespace quarry::exec {

/// One aggregate function. Its state for a group lies in the row of the group, and a state of
/// zeros has seen no value. Two states of the same group can be put together in any order.
class Aggregator {
  public:
    Aggregator() = default;
    Aggregator(const Aggregator&) = delete;
    Aggregator& operator=(const Aggregator&) = delete;
    Aggregator(Aggregator&&) = delete;
    Aggregator& operator=(Aggregator&&) = delete;
    virtual ~Aggregator() = default;

    /// Takes room for the state in the rows of this layout.
    virtual void place(RowLayout& layout) = 0;
    /// Whether the state has a text, whose memory has to be there before `update`.
    [[nodiscard]] virtual bool keeps_text() const { return false; }

    /// Adds the selected rows of the input to `groups`, one group for each of them. count(*) gets no input.
    /// `texts` has the memory for texts of a group.
    using Texts = std::function<TextArena&(const std::byte*)>;
    virtual void update(std::span<std::byte* const> groups, const Vector& input,
                        const SelectionVector& selection, const Texts& texts) const = 0;
    /// Adds the state of each row in `from` to the one in `into`. Without `texts` a text stays
    /// where it is, so `from` has to live as long as `into`.
    virtual void combine(std::span<std::byte* const> into, std::span<const std::byte* const> from,
                         TextArena* texts) const = 0;

    struct GroupError {
        std::size_t group; // the first one with an error
        Error error;
    };
    /// One value for each group. `owner` keeps the texts of the groups alive.
    [[nodiscard]] virtual std::expected<Vector, GroupError> finish(std::span<const std::byte* const> groups,
                                                                   const Vector::Owner& owner) const = 0;
};

/// `input` is the type of the argument. DISTINCT is the business of the caller.
[[nodiscard]] std::unique_ptr<Aggregator> make_aggregator(const bind::AggregateCall& call, const Type& input);

} // namespace quarry::exec

#pragma once

#include "engine/bind/plan.hpp"
#include "engine/exec/execute.hpp"
#include "engine/exec/row_table.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

/// A hash join has two steps. First the right side is pushed into a JoinTable,
/// then the left side is pushed through a JoinProbe that looks up its rows there.
/// Without keys every row of the left side meets every row of the right side.
namespace quarry::exec {

/// Instead of the number of a key: the left side of an IN is null.
inline constexpr std::uint32_t null_key = no_row - 1;

/// The build side: its rows, and for each key the rows that have it.
class JoinTable : public Sink {
  public:
    explicit JoinTable(const bind::Plan& plan);

    Result<void> push(DataChunk chunk) override;
    [[nodiscard]] bool wants_more() const override { return true; }
    /// Has to be called after the last row and before the first probe.
    void finish();

    /// All rows, also if a key had an error.
    [[nodiscard]] const RowStore& rows() const { return rows_; }

    /// For each selected row of the left side the number of its key, or `no_row`
    /// or `null_key`. An error in a key of the build side comes up here, because without a row on
    /// the left side nothing would have been compared.
    [[nodiscard]] Result<void> find(const DataChunk& chunk, std::vector<std::uint32_t>& numbers) const;
    /// The rows with a key, in the order in which they came.
    [[nodiscard]] std::span<const std::uint32_t> rows_of(std::uint32_t number) const {
        return std::span(ordered_).subspan(begins_[number], begins_[number + 1] - begins_[number]);
    }

    /// Whether the comparison of an IN is a key too. A null on either side then
    /// means that the answer is unknown, if there is any row at all.
    [[nodiscard]] bool member_is_key() const { return member_is_key_; }
    [[nodiscard]] bool has_null_member() const { return has_null_; }

  private:
    std::vector<bind::JoinKey> keys_;
    bool member_is_key_ = false;
    bool has_null_ = false;
    std::optional<Error> error_;
    RowStore rows_;
    RowTable table_;
    std::vector<std::uint32_t> numbers_; // the key of each row, or no_row if one of its values is null
    std::vector<std::uint32_t> begins_;
    std::vector<std::uint32_t> ordered_;
};

/// The probe side. Its rows keep their order, and the partners of one row have the
/// order of the build side.
class JoinProbe : public Sink {
  public:
    JoinProbe(const bind::Plan& plan, const JoinTable& table, const ExecuteOptions& options, Sink& next);

    Result<void> push(DataChunk chunk) override;
    [[nodiscard]] bool wants_more() const override { return next_.wants_more(); }
    /// The rows of the build side without a partner, for a full join.
    Result<void> finish();

  private:
    /// Rows that could be partners. The right one can be `no_row`: then the left row
    /// has no more pairs, and it is given with nulls if it had no partner.
    struct Pairs {
        std::vector<std::uint32_t> left;
        std::vector<std::uint32_t> right;
    };
    enum class Answer : std::uint8_t { no, unknown, yes };

    [[nodiscard]] Result<void> push_pairs(const DataChunk& chunk, const std::vector<std::uint32_t>& numbers);
    [[nodiscard]] Result<void> check_pairs(const DataChunk& chunk, const Pairs& pairs);
    [[nodiscard]] Result<void> give_answers(DataChunk chunk);
    /// The columns for the conditions, or those of the result.
    [[nodiscard]] DataChunk join_columns(const DataChunk& chunk, const Pairs& pairs, bool result) const;
    void answer_by_key(const DataChunk& chunk, const std::vector<std::uint32_t>& numbers);

    const bind::Join& node_;
    const JoinTable& table_;
    const ExecuteOptions& options_;
    Sink& next_;
    std::vector<Type> left_types_;
    // Positions in the columns of both sides, the right ones after the left ones.
    std::vector<std::size_t> output_;
    std::vector<std::size_t> condition_columns_;
    bool gives_pairs_;               // and not only left rows
    bool keeps_left_;                // also without a partner
    bool stops_early_;               // the first partner is enough
    std::vector<std::uint8_t> used_; // the rows of the build side that had a partner
    std::vector<Answer> answers_;    // for the rows of the chunk that is pushed now
};

} // namespace quarry::exec

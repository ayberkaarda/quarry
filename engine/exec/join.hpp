#pragma once

#include "engine/bind/plan.hpp"
#include "engine/exec/partitions.hpp"
#include "engine/exec/pipeline.hpp"
#include "engine/exec/sort.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

/// A hash join has two pipelines. The first one puts the rows of the right side into partitions,
/// from which hash tables are made. The second one looks up the rows of the left side in them.
/// Without keys every row of the left side meets every row of the right side.
///
/// Partitions of the right side without room in memory are in a file. The left rows that belong
/// to them go to a file too, and these pairs of partitions are joined at the end.
namespace quarry::exec {

/// What does not change while the join runs.
struct JoinShape {
    JoinShape(const bind::Plan& plan, bool ordered);

    /// A column of the result or of a condition: from the left side by its position in the chunk, or
    /// from the right side by its field in the stored rows.
    struct Place {
        bool right = false;
        std::size_t index = 0;
        std::size_t field = 0; // of a stored left row, if `right` is false
    };

    const bind::Join& node;
    std::vector<bind::JoinKey> keys;
    /// Whether the comparison of an IN is a key too. A null on either side then means that the
    /// answer is unknown, if there is any row at all.
    bool member_is_key = false;
    bool gives_pairs;         // and not only left rows
    bool keeps_left;          // also without a partner
    bool stops_early = false; // the first partner is enough
    bool ordered;             // the rows of the result have an order that somebody sees
    bool right_ordered;       // the partners of a left row are looked at in the order of the right side
    std::size_t left_width;   // columns of the left side
    std::size_t right_width;
    std::vector<Type> left_types;
    std::vector<Type> output_types;

    std::vector<Place> output;
    /// Which column of both sides together a condition finds where.
    std::vector<std::pair<std::size_t, Place>> condition_columns;

    // The stored rows of the right side: the keys and the columns that somebody needs.
    RowLayout right_rows{0, {}};
    std::vector<std::size_t> key_fields;                            // for each key
    std::vector<bool> key_is_column;                                // and not computed for the join
    std::vector<std::pair<std::size_t, std::size_t>> right_columns; // column and field
    // The stored rows of the left side, for partitions in a file.
    RowLayout left_rows{0, {}};
    std::vector<std::size_t> left_columns; // for each field

    // The header of a stored row. The hash comes first.
    static constexpr std::size_t same_offset = 8;  // the next right row with the same key
    static constexpr std::size_t used_offset = 16; // whether a right row had a partner, for a full join
    static constexpr std::size_t right_place_offset = 24;
    static constexpr std::size_t left_place_offset = 8;
};

/// Right rows that can be found by their keys.
struct JoinPart {
    explicit JoinPart(OperatorMemory& memory) : directory(memory) {}
    std::vector<Rows> rows;
    RowDirectory directory;
};

class HashJoin {
  public:
    /// `ordered`: the pairs have to come in the order of the left rows, and for each of them in the
    /// order of the right ones.
    HashJoin(Execution& execution, const bind::Plan& plan, std::optional<std::size_t> step, bool ordered);
    ~HashJoin();
    HashJoin(const HashJoin&) = delete;
    HashJoin(HashJoin&&) = delete;
    HashJoin& operator=(const HashJoin&) = delete;
    HashJoin& operator=(HashJoin&&) = delete;

    /// For the rows of the right side.
    [[nodiscard]] Stage& right();
    /// Whether they need an order.
    [[nodiscard]] bool right_is_ordered() const { return shape_.right_ordered; }
    /// The same for a plan. Without pairs the order only decides which error comes first.
    [[nodiscard]] static bool orders_right(const bind::Join& node, bool ordered);
    /// After the last right row. Gives the stage for the left side.
    [[nodiscard]] Result<Stage*> left(Stage& next);
    /// After the last left row: what is in files, and the right rows without a partner.
    [[nodiscard]] Result<void> finish();

    /// Whether a key of a right row had an error. The query gets it with the first left row.
    [[nodiscard]] bool right_key_failed() const { return error_.has_value(); }

    /// How many operators ask for memory.
    [[nodiscard]] static std::size_t operators(bool ordered) { return ordered ? 2 : 1; }

  private:
    class RightStage;
    class RightSink;
    class LeftStage;
    class LeftSink;
    class Prober;
    class UnusedSource;
    class SpilledSource;

    /// Makes the table of the rows of a part, for which there has to be memory.
    [[nodiscard]] Result<void> make_table(JoinPart& part, OperatorMemory& memory, const Worker& worker) const;
    /// Adds rows to it. False if a key was there already and `stop` says that this matters.
    [[nodiscard]] bool insert(JoinPart& part, std::span<std::byte* const> rows, bool stop) const;
    [[nodiscard]] Result<void> make_room();
    /// What the table for so many rows needs besides the rows.
    [[nodiscard]] std::uint64_t table_cost(std::size_t rows) const;
    /// What it takes to join right rows of so many bytes with blocks of left rows of at most so many. The
    /// memory for sorting is free again before the first left row is read.
    [[nodiscard]] std::uint64_t cost_with(std::uint64_t right_bytes, std::size_t right_rows,
                                          std::uint64_t left_bytes) const;
    /// Where pairs go: into the next stage, or first into a sort.
    [[nodiscard]] Stage& target() const { return sort_ ? static_cast<Stage&>(*sort_) : *next_; }

    Execution& execution_;
    std::optional<std::size_t> step_;
    JoinShape shape_;
    OperatorMemory memory_;
    Partitions right_;
    Execution::Collecting collecting_; // the right rows
    std::unique_ptr<RightStage> right_stage_;

    std::atomic<bool> any_right_ = false; // also rows with a null in their key
    std::atomic<bool> has_null_ = false;  // a key of the right side
    // The error in the key of the first right row that has one. It is only given if there is a
    // left row, because nothing is compared without one.
    std::atomic<std::uint64_t> error_morsel_ = UINT64_MAX;
    std::mutex error_mutex_;
    std::optional<Error> error_;

    std::vector<std::unique_ptr<JoinPart>> parts_; // null if it is in the file
    MemoryClaim unused_claim_;                     // to put the rows without a partner in order
    bool spilled_ = false;
    Stage* next_ = nullptr;
    std::unique_ptr<LeftStage> left_stage_;
    std::optional<Workspace> left_space_;
    std::unique_ptr<Partitions> left_;
    std::unique_ptr<SortStage> sort_;
    std::atomic<std::uint64_t> spilled_later_ = 0; // bytes, by partitions that were split again
    std::atomic<std::uint64_t> partitions_later_ = 0;
};

} // namespace quarry::exec

#pragma once

#include "engine/bind/plan.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

/// How many rows each step will give, from the statistics of the tables.
/// docs/internals/optimiser.md has the formulas.
namespace quarry::opt {

/// Computes an expression for all rows of a chunk, in which the columns are numbered by position.
/// Execution is a layer above this one, so it is handed in.
using Evaluate = std::function<Result<Vector>(const bind::Expression&, const DataChunk&)>;

/// Tests plan without statistics and with wrong ones: that makes other plans, but no
/// other results.
enum class StatisticsUse : std::uint8_t { real, none, wrong };
[[nodiscard]] std::string_view name_of(StatisticsUse use);

/// Where an estimate comes from. The later ones are worse.
enum class Basis : std::uint8_t {
    counted,       // the number of rows or nulls
    common_values, // the most common values and how often they come
    histogram,
    distinct, // the number of different values
    sample,   // the condition was computed for the values that the statistics have
    spread,   // mean and deviation of an aggregate
    guess,    // a fixed share, because nothing is known
};
[[nodiscard]] std::string_view name_of(Basis basis);

/// A condition and the share of rows for which it is true.
struct ShareNote {
    std::string condition;
    double share = 1;
    Basis basis = Basis::counted;
};

struct StepEstimate {
    double rows = 1;
    double nanoseconds = 0; // of this step alone
    Basis basis = Basis::counted;
    std::vector<ShareNote> notes{}; // only if texts are wanted
};

/// What is known about the values of a column of a plan.
struct ColumnFacts {
    double distinct = 0;   // in the whole table, 0 if nobody knows
    double nulls = 0;      // share of the rows
    double table_rows = 0; // of the table that the column is from, before any condition
    std::size_t scan = 0;  // columns of the same scan have the same number, 0 for none
    const storage::ColumnStatistics* statistics = nullptr;
    std::optional<double> truth{}; // the share of true, for the mark of a join
    /// Of the values of an aggregate function.
    struct Spread {
        double mean;
        double deviation;
    };
    std::optional<Spread> spread{};
};

/// Shares of the rows for which a condition is true and for which it is null.
struct Truth {
    double yes = 1;
    double null = 0;
};

/// The number of different values in `rows` rows that a condition has left of `all_rows`, which have
/// `distinct` values.
[[nodiscard]] double drawn(double distinct, double rows, double all_rows);

/// Whether a column of a projection is one of its input.
[[nodiscard]] bool passes_on(const bind::Plan& project, std::size_t index);
/// Whether a projection only leaves out columns.
[[nodiscard]] bool only_passes_on(const bind::Plan& project);

class Estimator {
  public:
    /// With `texts` the estimates say which conditions they come from.
    explicit Estimator(Evaluate evaluate, StatisticsUse use = StatisticsUse::real,
                       const bind::PlanText* texts = nullptr)
        : evaluate_(std::move(evaluate)), use_(use), texts_(texts) {}

    /// Looks at who uses which column in the whole plan. Rules that keep all uses can change it later.
    void begin(const bind::Plan& root);
    /// Whether a step above `part`, or the result of the query, uses each of its columns. A filter
    /// passes on what only its own conditions need. True for all of them without `begin`.
    [[nodiscard]] std::vector<bool> used_above(const bind::Plan& part) const;

    /// The rows that a step gives, at least 1. Estimates the steps below it too. Every
    /// step has to live as long as this object.
    double rows(const bind::Plan& plan);
    /// Null if `rows` has not seen the step.
    [[nodiscard]] const StepEstimate* find(const bind::Plan& plan) const;

    [[nodiscard]] const ColumnFacts& facts(std::size_t column) const;
    ColumnFacts& change_facts(std::size_t column) { return facts_[column]; }
    /// Outside of an outer join the columns of its `side` have more nulls. Each look at the join
    /// begins with this, which gives them the facts from before the first look.
    void begin_side(const bind::Plan& side);

    /// The share of rows for which all conditions are true. Bounds of the same column belong together.
    double share_of(std::span<const bind::Expression> conditions, std::vector<ShareNote>* notes = nullptr);
    /// The number of different values of an expression, 0 if nobody knows.
    double distinct_of(const bind::Expression& expression);
    [[nodiscard]] double nulls_of(const bind::Expression& expression) const;
    void note(Basis basis) { basis_ = std::max(basis_, basis); }
    /// The worst basis since the last call.
    Basis take_basis() { return std::exchange(basis_, Basis::counted); }
    [[nodiscard]] const bind::PlanText* texts() const { return texts_; }

  private:
    struct Interval; // of the values of a column

    StepEstimate estimate(const bind::Plan& plan);
    StepEstimate estimate_scan(const bind::Scan& scan, const bind::Plan& plan);
    StepEstimate estimate_project(const bind::Project& project, const bind::Plan& plan);
    StepEstimate estimate_aggregate(const bind::Aggregate& aggregate, const bind::Plan& plan);
    StepEstimate estimate_filter(const bind::Filter& filter, const bind::Plan& plan);
    void estimate_joins(const bind::Plan& plan);
    [[nodiscard]] double groups_of(const std::vector<bind::Expression>& groups, double rows);

    Truth truth_of(const bind::Expression& condition);
    Truth all_of(std::span<const bind::Expression* const> conditions,
                 std::vector<ShareNote>* notes = nullptr);
    Truth compare(const bind::Expression& condition);
    std::optional<Truth> sample(const bind::Expression& condition);
    Truth guess(double share);
    std::optional<std::pair<std::size_t, Interval>> bounds_of(const bind::Expression& condition);

    Evaluate evaluate_;
    StatisticsUse use_;
    const bind::PlanText* texts_;
    std::unordered_map<std::size_t, ColumnFacts> facts_;
    std::unordered_map<std::size_t, std::size_t> uses_; // of each column in the whole plan
    std::unordered_map<const bind::Plan*, StepEstimate> steps_;
    std::unordered_map<const bind::Plan*, std::unordered_map<std::size_t, ColumnFacts>> sides_;
    std::size_t scans_ = 0;
    Basis basis_ = Basis::counted;
};

} // namespace quarry::opt

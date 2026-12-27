#pragma once

#include "engine/common/cancel.hpp"
#include "engine/opt/estimate.hpp"
#include "engine/opt/join_order.hpp"

#include <array>
#include <chrono>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/// Makes a plan faster without changing its result, and says what it did and why.
/// docs/internals/optimiser.md explains the rules, the estimates and the costs.
namespace quarry::opt {

/// Each rule can be switched off. Tests run without each of them.
struct Rules {
    bool fold_constants = true;
    bool common_conditions = true;
    bool move_conditions = true;
    bool prune_columns = true;
    bool join_order = true;
    bool top_rows = true;

    [[nodiscard]] static constexpr Rules none() { return {false, false, false, false, false, false}; }
};

struct RuleInfo {
    std::string_view name; // for --without
    std::string_view title;
    std::string_view description;
    bool Rules::* enabled;
};
/// In the order in which they run.
[[nodiscard]] const std::array<RuleInfo, 6>& all_rules();

struct Settings {
    Rules rules{};
    StatisticsUse statistics = StatisticsUse::real;
    /// Orders for the joins of the query, as the decision log writes them. Each one belongs to the
    /// joins with exactly its tables, and the first of two to the joins that the log has first. An
    /// error if the rule for the order of the joins is off.
    std::vector<std::string> join_orders{};
    /// Write down every decision.
    bool explain = false;
    CancelToken cancel{};
};

/// Orders of the joins that the decision log lists for each group of joins.
inline constexpr std::size_t listed_orders = 20;

struct RuleChange {
    std::string text;
    std::optional<SourceRange> where; // in the query
};

struct RuleReport {
    const RuleInfo* rule = nullptr;
    bool enabled = true;
    std::vector<RuleChange> changes;    // empty if the plan is the same as before, and only then
    std::vector<bind::PlanLine> before; // empty too then
    std::vector<bind::PlanLine> after;
    std::chrono::nanoseconds time{};
};

/// One order of the joins and what became of it.
struct OrderReport {
    std::string order;
    double nanoseconds = 0; // expected for the joins alone
    double most_rows = 0;   // of the largest result between two joins
    bool chosen = false;
    bool written = false;
    std::string reason;
};

/// Joins that were put in order together.
struct JoinReport {
    struct Relation {
        std::string name;
        std::string table; // that it reads, or empty if it is more than one
        std::string step;
        double table_rows = 0;
        double rows = 0;
        bool dependent = false; // joined by a join that is not an inner one
        std::vector<std::string> needs;
    };
    std::vector<Relation> relations;
    std::vector<ShareNote> conditions;
    std::string algorithm;
    bool exhaustive = true;          // whether these were all orders that are possible
    double considered = 1;           // orders that were compared
    std::vector<OrderReport> orders; // the chosen one first, then the cheapest ones, and the one of the query
    std::string note;                // why the joins could not be put in any order, or empty
};

struct Decisions {
    std::vector<bind::PlanLine> written; // the plan before all rules
    std::vector<RuleReport> rules;
    std::vector<JoinReport> joins;
    std::chrono::nanoseconds time{}; // of the optimiser, without writing this down
};

struct Optimised {
    bind::PlanPtr plan;
    // Only with `Settings::explain`:
    std::vector<bind::PlanLine> lines;   // the steps of the plan
    std::vector<StepEstimate> estimates; // one for each line
    Decisions decisions;
};

[[nodiscard]] Result<Optimised> optimise(bind::PlanPtr plan, const Settings& settings,
                                         const Evaluate& evaluate);

} // namespace quarry::opt

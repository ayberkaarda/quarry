#pragma once

#include "engine/opt/cost.hpp"
#include "engine/opt/estimate.hpp"

#include <bitset>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

/// Joins that may run in another order. docs/internals/optimiser.md shows why the
/// result stays the same.
namespace quarry::opt {

inline constexpr std::size_t max_relations = 256;
using RelationSet = std::bitset<max_relations>;

/// Which relations are joined first. The first side probes, and the hash table is built from the second one.
struct JoinTree {
    std::size_t relation = 0;    // if there are no sides
    std::vector<JoinTree> sides; // none or two

    friend bool operator==(const JoinTree&, const JoinTree&) = default;
};

/// The inner joins that hang together in a plan with the conditions between them, and
/// the other joins on top of them. Each input of an inner join is a relation. The right
/// side of every other join is a relation as well, but it can only be joined
/// to rows that have all the relations it needs: it gives an answer for each row on
/// its left side and does not depend on anything else.
class JoinGraph {
  public:
    struct Relation {
        const bind::Plan* plan = nullptr;
        std::string name;
        const bind::Plan* joined_by = nullptr; // the join, if it is not an inner one
        RelationSet needs;                     // then: what its conditions use on the left side
        double rows = 1;
        double table_rows = 1; // before conditions
        bool one_row = false;  // whatever the statistics say
        // Only for joins that are not inner ones, for each row on the left side:
        double factor = 1; // rows of the result
        double pairs = 0;  // rows on the right side that are looked at
        double keys = 0;
        double condition_cost = 0;
        double build_copy = 0; // nanoseconds to copy one row
        Basis basis = Basis::counted;
    };
    /// A condition of the inner joins, or above them.
    struct Predicate {
        bind::Expression condition;
        RelationSet tables;
        bool is_key = false; // equality between different relations
        RelationSet left;    // which relations each side of the equality uses
        RelationSet right;
        double share = 1; // of the pairs of rows, for a key as if there was no other condition
        double cost = 0;  // nanoseconds for one pair
        Basis basis = Basis::guess;
        const bind::Plan* applied_at = nullptr; // the step of the plan that has it
        // For keys: numbers for their sides, equal ones for the same expression.
        std::size_t left_value = 0;
        std::size_t right_value = 0;
    };
    /// A step of the plan and the relations below it. Only a join has a right side.
    struct Node {
        const bind::Plan* plan;
        RelationSet left;
        RelationSet right;
        std::vector<bool> later; // for each predicate: a step above this one has it
    };

    /// Whether the joins at this step, or right below its conditions, are a graph.
    [[nodiscard]] static bool begins_at(const bind::Plan& plan);
    /// Whether the joins at this step, or below conditions and projections that only leave out columns, can
    /// be part of a larger graph.
    [[nodiscard]] static bool is_open(const bind::Plan& plan);
    /// Whether a condition of the step can fail, or it has to keep all rows of both sides. Then its two sides
    /// are the only relations, and they can only be exchanged.
    [[nodiscard]] static bool is_fixed(const bind::Plan& join);

    /// `plan` and `estimator` have to live as long as the graph.
    JoinGraph(const bind::Plan& plan, Estimator& estimator);

    [[nodiscard]] const std::vector<Relation>& relations() const { return relations_; }
    [[nodiscard]] const std::vector<Predicate>& predicates() const { return predicates_; }
    [[nodiscard]] const std::vector<Node>& nodes() const { return nodes_; }
    /// The order in the plan.
    [[nodiscard]] const JoinTree& written() const { return written_; }
    [[nodiscard]] RelationSet all() const;
    /// The kind of the join at the top if `is_fixed`, otherwise nothing.
    [[nodiscard]] const bind::Join* fixed() const { return fixed_; }

    /// The rows after joining these relations, in any order. Without the conditions in `later`.
    [[nodiscard]] double rows(const RelationSet& tables, const std::vector<bool>* later = nullptr) const;
    /// Nanoseconds to copy what later steps need of one row. `checked` are the relations whose
    /// predicates are done: a dependent join leaves its own ones to a filter above it.
    [[nodiscard]] double copy_cost(const RelationSet& tables, const RelationSet& checked) const;
    [[nodiscard]] double copy_cost(const RelationSet& tables) const { return copy_cost(tables, tables); }
    /// Whether every relation has the ones that it needs.
    [[nodiscard]] bool is_whole(const RelationSet& tables) const;
    /// Whether the right side can be joined to the left one.
    [[nodiscard]] bool can_join(const RelationSet& left, const RelationSet& right) const;
    /// Whether a condition says something about both sides. Joining others makes all pairs of rows.
    [[nodiscard]] bool are_linked(const RelationSet& left, const RelationSet& right) const;
    /// The relations that are linked to one of them.
    [[nodiscard]] const RelationSet& links(std::size_t relation) const { return links_[relation]; }

    /// The nanoseconds of one join.
    [[nodiscard]] double join_cost(const RelationSet& left, const RelationSet& right) const;
    /// The nanoseconds of all joins.
    [[nodiscard]] double cost(const JoinTree& tree) const;
    /// The pairs that an inner join looks at, if `share` of them passes the conditions that are no keys.
    [[nodiscard]] static double inner_pairs(const cost::JoinSize& size, double share);
    /// The relation if there is only one and it is joined by a join that is not an inner one.
    [[nodiscard]] const Relation* dependent(const RelationSet& tables) const;
    [[nodiscard]] static RelationSet tables_of(const JoinTree& tree);

    [[nodiscard]] StepEstimate estimate(const Node& node) const;

    /// "((plays ⋈ tracks) ⋈ stations)"
    [[nodiscard]] std::string to_text(const JoinTree& tree) const;

  private:
    struct Column {
        std::size_t relation;
        double copy;
        bool result = false;                 // steps above the joins need it
        std::vector<RelationSet> uses;       // by predicates
        std::vector<RelationSet> joins_with; // by the conditions of joins that are not inner ones
    };

    JoinTree add(const bind::Plan& plan);
    JoinTree add_relation(const bind::Plan& plan, const bind::Plan* joined_by);
    void add_predicate(const bind::Expression& condition);
    void add_key(const bind::JoinKey& key);
    void add_columns(const std::vector<bind::PlanColumn>& columns, std::size_t relation);
    void mark_applied(const bind::Plan& plan);
    [[nodiscard]] RelationSet tables_of(const bind::Expression& expression) const;
    void estimate_dependent(Relation& relation);
    void estimate_predicates();
    void estimate_full_join();
    [[nodiscard]] double smaller_side(const Predicate& key) const;
    void link_all();
    RelationSet add_nodes(const bind::Plan& plan, std::vector<bool>& later);

    Estimator& estimator_;
    const bind::Join* fixed_ = nullptr;
    std::vector<Relation> relations_;
    std::vector<Predicate> predicates_;
    std::vector<Node> nodes_;
    JoinTree written_;
    std::map<std::size_t, Column> columns_; // by number
    std::vector<RelationSet> links_;
    std::vector<double> value_distinct_; // for each side of a key, 0 if unknown
    std::vector<double> value_nulls_;
    std::vector<double> value_rows_;
    /// Two keys between the same relations have no more combinations than a table has rows.
    struct Correction {
        std::vector<std::size_t> keys; // numbers of predicates
        RelationSet tables;
        double factor;
    };
    std::vector<Correction> corrections_;
    std::optional<double> full_rows_;
};

/// Whether it can never give more than one row.
[[nodiscard]] bool gives_one_row(const bind::Plan& plan);

} // namespace quarry::opt

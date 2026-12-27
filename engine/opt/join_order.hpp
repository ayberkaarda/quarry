#pragma once

#include "engine/common/cancel.hpp"
#include "engine/opt/join_graph.hpp"

#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

/// Finds the cheapest order of the joins in a graph.
namespace quarry::opt {

/// With more relations than this a greedy search takes the place of dynamic programming.
inline constexpr std::size_t max_searched_relations = 12;

enum class OrderAlgorithm : std::uint8_t {
    dynamic_programming, // the cheapest of all orders
    greedy,              // always the join with the fewest rows next
    written,             // the order of the query was cheaper than what was found
    forced,              // somebody has asked for it
};
[[nodiscard]] std::string_view name_of(OrderAlgorithm algorithm);

struct OrderChoice {
    JoinTree tree;
    double nanoseconds = 0;
    OrderAlgorithm algorithm = OrderAlgorithm::dynamic_programming;
    /// How many orders there were to choose from. Exchanging the sides of a join makes no new one.
    double considered = 1;
    /// Whether these were all. A greedy search has only its own order and the one of the query.
    bool exhaustive = true;
    /// The cheapest orders, beginning with the best one.
    std::vector<JoinTree> best;
    std::chrono::nanoseconds
        listing{}; // the time for `best` and `considered`, which the choice does not need
};

/// `listed` is how many of the best orders are wanted.
[[nodiscard]] Result<OrderChoice> choose_order(const JoinGraph& graph, std::size_t listed = 0,
                                               const CancelToken& cancel = {});

/// An order as `JoinGraph::to_text` writes it. The signs between the names can be left out.
class WrittenOrder {
  public:
    [[nodiscard]] static Result<WrittenOrder> read(std::string_view text);

    /// Whether it has exactly the relations of the graph.
    [[nodiscard]] bool fits(const JoinGraph& graph) const;
    /// Fails if a relation is joined before one that it needs.
    [[nodiscard]] Result<JoinTree> tree(const JoinGraph& graph) const;

  private:
    struct Node {
        std::string name; // if there are no sides
        std::vector<Node> sides;
    };
    static Result<Node> read(std::string_view text, std::size_t& position, std::size_t depth);
    static Result<JoinTree> match(const Node& node, const JoinGraph& graph);

    Node root_;
    std::vector<std::string> names_;
};

/// Whether both join the same relations with each other, on whichever side.
[[nodiscard]] bool same_joins(const JoinTree& a, const JoinTree& b);

/// Why `other` was not taken, in one or two sentences.
[[nodiscard]] std::string reason_against(const JoinGraph& graph, const JoinTree& other,
                                         const JoinTree& chosen);

/// The steps for an order. Takes the relations out of `plan`, for which the graph was made.
[[nodiscard]] bind::PlanPtr build_joins(const JoinGraph& graph, const JoinTree& tree, bind::PlanPtr plan);

} // namespace quarry::opt

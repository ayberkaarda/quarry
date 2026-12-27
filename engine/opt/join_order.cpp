#include "engine/opt/join_order.hpp"

#include "engine/common/text.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <format>
#include <limits>
#include <queue>
#include <utility>

namespace quarry::opt {

namespace {

using namespace bind;

constexpr double infinite = std::numeric_limits<double>::infinity();
/// An order has to be cheaper by more than rounding, or else the first one stays.
constexpr double clearly = 1 - 1e-9;

using Mask = std::uint32_t;

RelationSet to_set(Mask mask) { return {mask}; }
Mask to_mask(const RelationSet& tables) {
    return static_cast<Mask>((tables & RelationSet(~Mask{0})).to_ulong());
}

/// Dynamic programming over sets of relations: the best order of a set is the best
/// orders of two parts and one join. The rows of a set do not depend on the order.
class Search {
  public:
    Search(const JoinGraph& graph, const CancelToken& cancel)
        : graph_(graph), cancel_(cancel), count_(graph.relations().size()), sets_(std::size_t{1} << count_) {
        for (const JoinGraph::Predicate& predicate : graph.predicates()) {
            conditions_.push_back({to_mask(predicate.tables), to_mask(predicate.left),
                                   to_mask(predicate.right), predicate.is_key, predicate.share,
                                   predicate.cost});
        }
        for (std::size_t index = 0; index < count_; ++index) {
            links_.push_back(to_mask(graph.links(index)));
            const Mask bit = Mask{1} << index;
            const JoinGraph::Relation& relation = graph.relations()[index];
            dependent_ |= relation.joined_by != nullptr ? bit : 0;
            one_row_ |= relation.one_row ? bit : 0;
        }
    }

    Result<void> run() {
        for (Mask set = 1; set < sets_.size(); ++set) {
            QUARRY_CHECK(check(set));
            Set& entry = sets_[set];
            entry.whole = graph_.is_whole(to_set(set));
            if (!entry.whole)
                continue;
            entry.rows = graph_.rows(to_set(set));
            entry.copy = graph_.copy_cost(to_set(set));
            for (std::size_t index = 0; index < count_; ++index)
                entry.links |= (set >> index & 1U) != 0 ? links_[index] : 0;
        }
        add_written(graph_.written());
        for (Mask set = 1; set < sets_.size(); ++set) {
            QUARRY_CHECK(check(set));
            if (sets_[set].whole || std::has_single_bit(set))
                find_best(set);
        }
        return {};
    }

    [[nodiscard]] double cost() const { return sets_.back().cost; }
    [[nodiscard]] JoinTree tree() const { return tree_of(static_cast<Mask>(sets_.size() - 1)); }

    /// The cheapest orders and how many there are in all.
    [[nodiscard]] Result<std::pair<std::vector<JoinTree>, double>> best(std::size_t most) const {
        std::vector<std::vector<Order>> orders(sets_.size());
        std::vector<double> counts(sets_.size());
        for (Mask set = 1; set < sets_.size(); ++set) {
            QUARRY_CHECK(check(set));
            if (std::has_single_bit(set)) {
                orders[set].push_back({});
                counts[set] = 1;
            } else if (sets_[set].whole) {
                list_orders(set, most, orders, counts);
            }
        }
        std::vector<JoinTree> trees;
        trees.reserve(orders.back().size());
        for (std::size_t index = 0; index < orders.back().size(); ++index)
            trees.push_back(tree_of(orders, static_cast<Mask>(sets_.size() - 1), index));
        return std::pair(std::move(trees), counts.back());
    }

  private:
    struct Set {
        bool whole = false;
        double rows = 0;
        double copy = 0;
        Mask links = 0;
        double cost = infinite;
        Mask left = 0; // of the best order; the right side is the rest
        Mask written = 0;
    };
    struct Condition {
        Mask tables;
        Mask left;
        Mask right;
        bool is_key;
        double share;
        double cost;
    };
    struct Order {
        double cost = 0;
        Mask left = 0;
        Mask right = 0;
        // Which of the best orders of both sides.
        std::size_t left_order = 0;
        std::size_t right_order = 0;

        friend bool operator>(const Order& a, const Order& b) { return a.cost > b.cost; }
    };

    /// One set takes at most as long as a few thousand joins.
    [[nodiscard]] Result<void> check(Mask set) const {
        if (set % 32 == 0 && cancel_.should_stop())
            return cancelled();
        return {};
    }

    // NOLINTNEXTLINE(misc-no-recursion)
    Mask add_written(const JoinTree& tree) {
        if (tree.sides.empty())
            return Mask{1} << tree.relation;
        const Mask left = add_written(tree.sides[0]);
        const Mask set = left | add_written(tree.sides[1]);
        sets_[set].written = left;
        return set;
    }

    [[nodiscard]] bool can_join(Mask left, Mask right) const {
        if (!sets_[left].whole)
            return false;
        // The set of both is whole, so a dependent relation finds all that it needs on the left side.
        if (std::has_single_bit(right) && (right & dependent_) != 0)
            return true;
        return sets_[right].whole &&
               ((sets_[left].links & right) != 0 || (left & ~one_row_) == 0 || (right & ~one_row_) == 0);
    }

    [[nodiscard]] double join_cost(Mask left, Mask right) const {
        if ((right & dependent_) != 0 && std::has_single_bit(right))
            return graph_.join_cost(to_set(left), to_set(right));
        const Mask both = left | right;
        cost::JoinSize size{.probe = sets_[left].rows,
                            .build = sets_[right].rows,
                            .output = sets_[both].rows,
                            .build_copy = sets_[right].copy,
                            .output_copy = sets_[both].copy};
        double share = 1;
        for (const Condition& condition : conditions_) {
            if ((condition.tables & ~both) != 0 || (condition.tables & left) == 0 ||
                (condition.tables & right) == 0)
                continue;
            const bool straight = (condition.left & ~left) == 0 && (condition.right & ~right) == 0;
            const bool crossed = (condition.left & ~right) == 0 && (condition.right & ~left) == 0;
            if (condition.is_key && (straight || crossed)) {
                ++size.keys;
            } else {
                share *= condition.share;
                size.condition += condition.cost;
            }
        }
        size.pairs = JoinGraph::inner_pairs(size, share);
        return cost::join(size);
    }

    void find_best(Mask set) {
        Set& entry = sets_[set];
        if (std::has_single_bit(set)) {
            entry.cost = 0;
            return;
        }
        const auto look = [&](Mask left, bool any_pairs) {
            const Mask right = set ^ left;
            if (any_pairs ? !graph_.can_join(to_set(left), to_set(right)) : !can_join(left, right))
                return;
            const double below = sets_[left].cost + sets_[right].cost;
            const double cost = below + (below < entry.cost ? join_cost(left, right) : 0);
            if (cost < entry.cost * clearly || (entry.left == 0 && cost < infinite)) {
                entry.cost = cost;
                entry.left = left;
            }
        };
        // The order of the query first: it stays if no other one is better.
        if (entry.written != 0)
            look(entry.written, true);
        for (Mask left = (set - 1) & set; left != 0; left = (left - 1) & set)
            look(left, false);
    }

    void list_orders(Mask set, std::size_t most, std::vector<std::vector<Order>>& orders,
                     std::vector<double>& counts) const {
        std::priority_queue<Order, std::vector<Order>, std::greater<>> next;
        for (Mask left = (set - 1) & set; left != 0; left = (left - 1) & set) {
            const Mask right = set ^ left;
            const bool straight = can_join(left, right) && !orders[right].empty() && !orders[left].empty();
            const bool crossed = can_join(right, left) && !orders[right].empty() && !orders[left].empty();
            if (!straight || (crossed && left < right))
                continue; // comes with exchanged sides
            Order order{.left = left, .right = right};
            double own = join_cost(left, right);
            if (const double other = crossed ? join_cost(right, left) : infinite; other < own) {
                own = other;
                std::swap(order.left, order.right);
            }
            order.cost = own + orders[left][0].cost + orders[right][0].cost;
            counts[set] += counts[left] * counts[right];
            next.push(order);
        }
        while (!next.empty() && orders[set].size() < most) {
            const Order order = next.top();
            next.pop();
            orders[set].push_back(order);
            const auto& left = orders[order.left];
            const auto& right = orders[order.right];
            const auto push = [&](std::size_t left_order, std::size_t right_order) {
                if (left_order >= left.size() || right_order >= right.size())
                    return;
                Order other = order;
                other.left_order = left_order;
                other.right_order = right_order;
                other.cost += left[left_order].cost - left[order.left_order].cost + right[right_order].cost -
                              right[order.right_order].cost;
                next.push(other);
            };
            // Every pair is reached in one way only.
            push(order.left_order, order.right_order + 1);
            if (order.right_order == 0)
                push(order.left_order + 1, 0);
        }
    }

    // NOLINTNEXTLINE(misc-no-recursion)
    [[nodiscard]] JoinTree tree_of(Mask set) const {
        if (std::has_single_bit(set))
            return {.relation = static_cast<std::size_t>(std::countr_zero(set)), .sides = {}};
        const Mask left = sets_[set].left;
        return {.relation = 0, .sides = {tree_of(left), tree_of(set ^ left)}};
    }
    // NOLINTNEXTLINE(misc-no-recursion)
    [[nodiscard]] static JoinTree tree_of(const std::vector<std::vector<Order>>& orders, Mask set,
                                          std::size_t index) {
        if (std::has_single_bit(set))
            return {.relation = static_cast<std::size_t>(std::countr_zero(set)), .sides = {}};
        const Order& order = orders[set][index];
        return {.relation = 0,
                .sides = {tree_of(orders, order.left, order.left_order),
                          tree_of(orders, order.right, order.right_order)}};
    }

    const JoinGraph& graph_;
    const CancelToken& cancel_;
    std::size_t count_;
    std::vector<Set> sets_;
    std::vector<Condition> conditions_;
    std::vector<Mask> links_;
    Mask dependent_ = 0;
    Mask one_row_ = 0;
};

/// Joins the two parts with the fewest rows in the result, again and again.
Result<JoinTree> search_greedily(const JoinGraph& graph, const CancelToken& cancel) {
    struct Part {
        RelationSet tables;
        JoinTree tree;
        bool used = false;
    };
    std::vector<Part> parts;
    parts.reserve(graph.relations().size());
    for (std::size_t index = 0; index < graph.relations().size(); ++index)
        parts.push_back({RelationSet().set(index), {.relation = index, .sides = {}}});
    // The rows for each pair of parts, infinite if they cannot be joined yet.
    std::vector<std::vector<double>> rows;
    const auto rows_of = [&](const Part& a, const Part& b, bool linked) {
        const bool possible = graph.can_join(a.tables, b.tables) || graph.can_join(b.tables, a.tables);
        const bool wanted =
            !linked || graph.are_linked(a.tables, b.tables) || graph.are_linked(b.tables, a.tables);
        return possible && wanted ? graph.rows(a.tables | b.tables) : infinite;
    };
    const auto add_row = [&](std::size_t part) {
        rows.emplace_back(part, infinite);
        for (std::size_t other = 0; other < part; ++other) {
            if (!parts[other].used)
                rows[part][other] = rows_of(parts[part], parts[other], true);
        }
    };
    for (std::size_t part = 0; part < parts.size(); ++part)
        add_row(part);
    for (std::size_t left = parts.size(); left > 1; --left) {
        if (cancel.should_stop())
            return cancelled();
        double best = infinite;
        std::pair<std::size_t, std::size_t> pair;
        for (const bool linked : {true, false}) {
            for (std::size_t a = 0; a < parts.size(); ++a) {
                for (std::size_t b = 0; b < a && !parts[a].used; ++b) {
                    if (parts[b].used)
                        continue;
                    const double found = linked ? rows[a][b] : rows_of(parts[a], parts[b], false);
                    if (found < best) {
                        best = found;
                        pair = {b, a};
                    }
                }
            }
            if (best < infinite)
                break;
        }
        Part& a = parts[pair.first];
        Part& b = parts[pair.second];
        const bool straight = graph.can_join(a.tables, b.tables);
        const bool crossed = graph.can_join(b.tables, a.tables);
        const bool exchange = !straight || (crossed && graph.join_cost(b.tables, a.tables) <
                                                           graph.join_cost(a.tables, b.tables));
        a.used = true;
        b.used = true;
        Part both{a.tables | b.tables, {.relation = 0, .sides = {std::move(a.tree), std::move(b.tree)}}};
        if (exchange)
            std::swap(both.tree.sides[0], both.tree.sides[1]);
        parts.push_back(std::move(both));
        add_row(parts.size() - 1);
    }
    return std::move(parts.back().tree);
}

struct Step {
    const JoinTree* tree;
    RelationSet left;
    RelationSet right;
    double cost;
};

// NOLINTNEXTLINE(misc-no-recursion)
RelationSet add_steps(const JoinGraph& graph, const JoinTree& tree, std::vector<Step>& steps) {
    if (tree.sides.empty())
        return RelationSet().set(tree.relation);
    const RelationSet left = add_steps(graph, tree.sides[0], steps);
    const RelationSet right = add_steps(graph, tree.sides[1], steps);
    steps.push_back({&tree, left, right, graph.join_cost(left, right)});
    return left | right;
}

/// 1234567 as 1,234,567
std::string with_commas(double number) {
    if (number >= 1e18)
        return std::format("{:.1e}", number);
    std::string text = std::format("{:.0f}", number);
    for (std::size_t place = text.size(); place > 3;) {
        place -= 3;
        text.insert(place, ",");
    }
    return text;
}

std::string milliseconds(double nanoseconds) { return std::format("{:.3g} ms", nanoseconds / 1e6); }

class Builder {
  public:
    Builder(const JoinGraph& graph, PlanPtr& plan) : graph_(graph), relations_(graph.relations().size()) {
        take(plan);
    }

    // NOLINTNEXTLINE(misc-no-recursion)
    PlanPtr build(const JoinTree& tree) {
        if (tree.sides.empty())
            return build_relation(tree.relation);
        PlanPtr left = build(tree.sides[0]);
        const RelationSet left_tables = JoinGraph::tables_of(tree.sides[0]);
        const RelationSet right_tables = JoinGraph::tables_of(tree.sides[1]);
        const RelationSet both = left_tables | right_tables;
        const JoinGraph::Relation* dependent = graph_.dependent(right_tables);
        Join join;
        std::vector<Expression> above;
        for (const JoinGraph::Predicate& predicate : graph_.predicates()) {
            const auto within = [&](const RelationSet& part, const RelationSet& tables) {
                return (part & ~tables).none();
            };
            if (!within(predicate.tables, both) || within(predicate.tables, left_tables) ||
                (dependent == nullptr && within(predicate.tables, right_tables)))
                continue;
            const auto& sides = predicate.condition.arguments;
            if (dependent != nullptr) {
                above.push_back(predicate.condition);
            } else if (predicate.is_key && within(predicate.left, left_tables) &&
                       within(predicate.right, right_tables)) {
                join.keys.push_back({sides[0], sides[1]});
            } else if (predicate.is_key && within(predicate.right, left_tables) &&
                       within(predicate.left, right_tables)) {
                join.keys.push_back({sides[1], sides[0]});
            } else {
                join.conditions.push_back(predicate.condition);
            }
        }
        if (dependent == nullptr)
            return make_join(std::move(join), std::move(left), build(tree.sides[1]));
        join = std::get<Join>(dependent->joined_by->node);
        std::optional<PlanColumn> mark;
        if (join.kind == JoinKind::mark)
            mark = dependent->joined_by->columns.back();
        PlanPtr plan = make_join(std::move(join), std::move(left),
                                 std::move(relations_[tree.sides[1].relation]), std::move(mark));
        return make_filter(std::move(plan), std::move(above));
    }

  private:
    // NOLINTNEXTLINE(misc-no-recursion)
    void take(PlanPtr& plan) {
        for (std::size_t index = 0; index < relations_.size(); ++index) {
            if (graph_.relations()[index].plan == plan.get()) {
                relations_[index] = std::move(plan);
                return;
            }
        }
        for (PlanPtr& input : plan->inputs)
            take(input);
    }

    PlanPtr build_relation(std::size_t index) {
        PlanPtr plan = std::move(relations_[index]);
        std::vector<Expression> conditions;
        for (const JoinGraph::Predicate& predicate : graph_.predicates()) {
            if (predicate.tables == RelationSet().set(index))
                conditions.push_back(predicate.condition);
        }
        if (auto* filter = std::get_if<Filter>(&plan->node)) {
            for (Expression& condition : conditions)
                filter->conditions.push_back(std::move(condition));
            return plan;
        }
        return make_filter(std::move(plan), std::move(conditions));
    }

    const JoinGraph& graph_;
    std::vector<PlanPtr> relations_;
};

} // namespace

std::string_view name_of(OrderAlgorithm algorithm) {
    switch (algorithm) {
    case OrderAlgorithm::dynamic_programming:
        return "dynamic programming";
    case OrderAlgorithm::greedy:
        return "greedy search";
    case OrderAlgorithm::written:
        return "as written";
    case OrderAlgorithm::forced:
        break;
    }
    return "forced";
}

Result<OrderChoice> choose_order(const JoinGraph& graph, std::size_t listed, const CancelToken& cancel) {
    OrderChoice choice;
    const double written = graph.cost(graph.written());
    if (graph.relations().size() <= max_searched_relations) {
        Search search(graph, cancel);
        QUARRY_CHECK(search.run());
        choice.tree = search.tree();
        choice.nanoseconds = search.cost();
        if (listed > 0) {
            const auto begin = std::chrono::steady_clock::now();
            QUARRY_ASSIGN(std::tie(choice.best, choice.considered), search.best(listed));
            choice.listing = std::chrono::steady_clock::now() - begin;
        }
        return choice;
    }
    choice.algorithm = OrderAlgorithm::greedy;
    QUARRY_ASSIGN(choice.tree, search_greedily(graph, cancel));
    choice.nanoseconds = graph.cost(choice.tree);
    choice.considered = 2;
    choice.exhaustive = false;
    if (written <= choice.nanoseconds) {
        choice.algorithm = OrderAlgorithm::written;
        choice.tree = graph.written();
        choice.nanoseconds = written;
    }
    if (listed > 0)
        choice.best.push_back(choice.tree);
    return choice;
}

// NOLINTNEXTLINE(misc-no-recursion)
bool same_joins(const JoinTree& a, const JoinTree& b) {
    if (a.sides.empty() || b.sides.empty())
        return a.sides.empty() && b.sides.empty() && a.relation == b.relation;
    const bool straight = JoinGraph::tables_of(a.sides[0]) == JoinGraph::tables_of(b.sides[0]);
    return same_joins(a.sides[0], b.sides[straight ? 0 : 1]) &&
           same_joins(a.sides[1], b.sides[straight ? 1 : 0]);
}

std::string reason_against(const JoinGraph& graph, const JoinTree& other, const JoinTree& chosen) {
    std::vector<Step> steps;
    std::vector<Step> best;
    add_steps(graph, other, steps);
    add_steps(graph, chosen, best);
    // The dearest step that the other order does not have.
    const auto dearest = [](const std::vector<Step>& from, const std::vector<Step>& without) {
        const Step* found = nullptr;
        for (const Step& step : from) {
            const bool shared = std::ranges::any_of(without, [&](const Step& known) {
                return known.left == step.left && known.right == step.right;
            });
            if (!shared && (found == nullptr || step.cost > found->cost))
                found = &step;
        }
        return found;
    };
    const Step* const worst = dearest(steps, best);
    const Step* const instead = dearest(best, steps);
    if (worst == nullptr || instead == nullptr)
        return "It is the same order.";
    if (worst->left == instead->right && worst->right == instead->left) {
        return std::format("In {} the hash table would have {} rows and not {}.", graph.to_text(*worst->tree),
                           with_commas(graph.rows(worst->right)), with_commas(graph.rows(worst->left)));
    }
    return std::format("{} takes {} and gives {} rows. The dearest step that only the chosen order has is {} "
                       "with {} and {} rows.",
                       graph.to_text(*worst->tree), milliseconds(worst->cost),
                       with_commas(graph.rows(worst->left | worst->right)), graph.to_text(*instead->tree),
                       milliseconds(instead->cost), with_commas(graph.rows(instead->left | instead->right)));
}

// ---- orders as text

namespace {

constexpr std::array<std::string_view, 6> signs = {"⋈", "⟕", "⟕?", "⋉", "▷", "⟗"};

std::unexpected<Error> no_order(std::string_view problem) {
    return fail(ErrorCode::syntax, std::format("this is no order of joins: {}", problem),
                "write it like ((a b) c)");
}

} // namespace

// NOLINTNEXTLINE(misc-no-recursion)
Result<WrittenOrder::Node> WrittenOrder::read(std::string_view text, std::size_t& position,
                                              std::size_t depth) {
    const auto skip = [&] {
        while (position < text.size()) {
            const auto sign = std::ranges::find_if(signs, [&](std::string_view candidate) {
                return text.substr(position).starts_with(candidate);
            });
            if (sign != signs.end()) {
                position += sign->size();
            } else if (text[position] == ' ' || text[position] == '\t' || text[position] == ',' ||
                       text[position] == '?') {
                ++position;
            } else {
                break;
            }
        }
    };
    skip();
    if (depth > max_relations)
        return no_order("it has too many levels");
    if (position == text.size())
        return no_order("a table is missing");
    Node node;
    if (text[position] == '(') {
        ++position;
        for (int side = 0; side < 2; ++side) {
            QUARRY_TRY(read_side, read(text, position, depth + 1));
            node.sides.push_back(std::move(read_side));
        }
        skip();
        if (position == text.size() || text[position] != ')')
            return no_order("every pair of parentheses joins two sides");
        ++position;
        return node;
    }
    if (text[position] == ')')
        return no_order("every pair of parentheses joins two sides");
    if (text[position] == '"') {
        for (++position; position < text.size(); ++position) {
            if (text[position] == '"') {
                if (position + 1 == text.size() || text[position + 1] != '"')
                    break;
                ++position;
            }
            node.name += text[position];
        }
        if (position == text.size())
            return no_order("a quote is not closed");
        ++position;
        return node;
    }
    const std::size_t end = std::min(text.find_first_of(" \t,()\"", position), text.size());
    node.name = text.substr(position, end - position);
    position = end;
    return node;
}

Result<WrittenOrder> WrittenOrder::read(std::string_view text) {
    WrittenOrder order;
    std::size_t position = 0;
    QUARRY_ASSIGN(order.root_, read(text, position, 0));
    if (text.find_first_not_of(" \t", position) != std::string_view::npos)
        return no_order("something follows the last parenthesis");
    if (order.root_.sides.empty())
        return no_order("it has only one table");
    const auto add = [&](this const auto& self, const Node& node) -> void {
        if (node.sides.empty())
            order.names_.push_back(lower_case(node.name));
        for (const Node& side : node.sides)
            self(side);
    };
    add(order.root_);
    std::ranges::sort(order.names_);
    return order;
}

bool WrittenOrder::fits(const JoinGraph& graph) const {
    std::vector<std::string> names;
    for (const JoinGraph::Relation& relation : graph.relations())
        names.push_back(lower_case(relation.name));
    std::ranges::sort(names);
    return names == names_;
}

Result<JoinTree> WrittenOrder::tree(const JoinGraph& graph) const { return match(root_, graph); }

// NOLINTNEXTLINE(misc-no-recursion)
Result<JoinTree> WrittenOrder::match(const Node& node, const JoinGraph& graph) {
    if (node.sides.empty()) {
        const auto& relations = graph.relations();
        const auto found = std::ranges::find_if(relations, [&](const JoinGraph::Relation& relation) {
            return same_name(relation.name, node.name);
        });
        return JoinTree{.relation = static_cast<std::size_t>(found - relations.begin()), .sides = {}};
    }
    JoinTree tree;
    for (const Node& side : node.sides) {
        QUARRY_TRY(matched, match(side, graph));
        tree.sides.push_back(std::move(matched));
    }
    const RelationSet left = JoinGraph::tables_of(tree.sides[0]);
    const RelationSet right = JoinGraph::tables_of(tree.sides[1]);
    if (!graph.can_join(left, right)) {
        return fail(ErrorCode::binding,
                    std::format("{} is not possible, the result could be another one", graph.to_text(tree)),
                    "EXPLAIN (ORDERS) lists orders of the query");
    }
    return tree;
}

PlanPtr build_joins(const JoinGraph& graph, const JoinTree& tree, PlanPtr plan) {
    return Builder(graph, plan).build(tree);
}

} // namespace quarry::opt

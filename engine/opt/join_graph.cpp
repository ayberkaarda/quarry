#include "engine/opt/join_graph.hpp"

#include "engine/common/text.hpp"
#include "engine/opt/cost.hpp"
#include "engine/opt/failure.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <numeric>
#include <set>
#include <utility>

namespace quarry::opt {

namespace {

using namespace bind;

/// Numbers stay finite, however many tables there are.
constexpr double most_rows = 1e100;
constexpr double least_share = 1e-100;
/// An anti join is never expected to leave less than this share of its rows.
constexpr double least_left = 0.01;

// NOLINTNEXTLINE(misc-no-recursion)
std::size_t count_relations(const Plan& plan) {
    if (!JoinGraph::is_open(plan))
        return 1;
    const auto* join = std::get_if<Join>(&plan.node);
    if (join == nullptr)
        return count_relations(*plan.inputs[0]);
    return count_relations(*plan.inputs[0]) +
           (join->kind == JoinKind::inner ? count_relations(*plan.inputs[1]) : 1);
}

// NOLINTNEXTLINE(misc-no-recursion)
void add_names(const Plan& plan, std::vector<std::string>& names) {
    if (const auto* scan = std::get_if<Scan>(&plan.node))
        names.push_back(scan->alias);
    for (const PlanPtr& input : plan.inputs)
        add_names(*input, names);
}

/// The table, or for other steps the tables below them.
std::string tables_in(const Plan& plan) {
    std::vector<std::string> names;
    add_names(plan, names);
    // The joins inside may have got another order.
    std::ranges::sort(names);
    std::string text;
    static constexpr std::size_t longest = 60;
    for (const std::string& name : names) {
        if (text.size() + name.size() > longest) {
            text += "+...";
            break;
        }
        text += (text.empty() ? "" : "+") + name;
    }
    return text.empty() ? "row" : text;
}

std::string quoted(const std::string& name) {
    const bool plain = std::ranges::all_of(name, [](char character) {
        const auto byte = static_cast<unsigned char>(character);
        return (byte >= 0x80 && byte != 0xe2) || (byte >= '0' && byte <= '9') ||
               (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || byte == '_' || byte == '+' ||
               byte == '#' || byte == '.';
    });
    if (plain && !name.empty())
        return name;
    std::string text = "\"";
    for (const char character : name)
        text += character == '"' ? "\"\"" : std::string(1, character);
    return text + "\"";
}

/// Whether the keys of the join are different for all rows of its right side.
// NOLINTNEXTLINE(misc-no-recursion)
bool has_one_partner(const Join& join, const Plan& right) {
    if (gives_one_row(right))
        return true;
    if (std::holds_alternative<Filter>(right.node) || std::holds_alternative<Project>(right.node))
        return has_one_partner(join, *right.inputs[0]);
    const auto* aggregate = std::get_if<Aggregate>(&right.node);
    if (aggregate == nullptr)
        return false;
    for (std::size_t group = 0; group < aggregate->groups.size(); ++group) {
        const bool compared = std::ranges::any_of(join.keys, [&](const JoinKey& key) {
            return key.right.operation == Operation::column && key.right.index == right.columns[group].id;
        });
        if (!compared)
            return false;
    }
    return true;
}

template <class Function>
void for_each_table(const RelationSet& tables, std::size_t count, Function function) {
    for (std::size_t index = 0; index < count; ++index) {
        if (tables.test(index))
            function(index);
    }
}

bool contains(const RelationSet& all, const RelationSet& part) { return (part & ~all).none(); }

std::size_t root_of(std::vector<std::size_t>& parents, std::size_t index) {
    while (parents[index] != index)
        index = parents[index] = parents[parents[index]];
    return index;
}

} // namespace

// NOLINTNEXTLINE(misc-no-recursion)
bool gives_one_row(const Plan& plan) {
    if (const auto* aggregate = std::get_if<Aggregate>(&plan.node))
        return aggregate->groups.empty();
    if (const auto* limit = std::get_if<Limit>(&plan.node); limit != nullptr && limit->count.value_or(2) <= 1)
        return true;
    return std::holds_alternative<OneRow>(plan.node) ||
           (plan.inputs.size() == 1 && gives_one_row(*plan.inputs[0]));
}

bool JoinGraph::begins_at(const Plan& plan) {
    return std::holds_alternative<Join>(plan.node) ||
           (std::holds_alternative<Filter>(plan.node) && is_open(plan));
}

// NOLINTNEXTLINE(misc-no-recursion)
bool JoinGraph::is_open(const Plan& plan) {
    if (const auto* filter = std::get_if<Filter>(&plan.node))
        return std::ranges::none_of(filter->conditions, can_fail) && is_open(*plan.inputs[0]);
    if (std::holds_alternative<Project>(plan.node))
        return only_passes_on(plan) && is_open(*plan.inputs[0]);
    return std::holds_alternative<Join>(plan.node) && !is_fixed(plan);
}

bool JoinGraph::is_fixed(const Plan& join) {
    if (std::get<Join>(join.node).kind == JoinKind::full)
        return true;
    bool fails = false;
    for_each_expression(join, [&](const Expression& expression) { fails = fails || can_fail(expression); });
    return fails;
}

// ---- reading the plan

JoinGraph::JoinGraph(const Plan& plan, Estimator& estimator) : estimator_(estimator) {
    const auto* join = std::get_if<Join>(&plan.node);
    if (join != nullptr && (is_fixed(plan) || count_relations(plan) > max_relations)) {
        fixed_ = join;
        const bool both = join->kind == JoinKind::inner || join->kind == JoinKind::full;
        written_.sides.push_back(add_relation(*plan.inputs[0], nullptr));
        written_.sides.push_back(add_relation(*plan.inputs[1], both ? nullptr : &plan));
        if (both) {
            for (const JoinKey& key : join->keys)
                add_key(key);
            for (const Expression& condition : join->conditions)
                add_predicate(condition);
        }
    } else {
        written_ = add(plan);
    }
    const std::vector<bool> used = estimator_.used_above(plan);
    for (std::size_t index = 0; index < used.size(); ++index) {
        if (const auto found = columns_.find(plan.columns[index].id); found != columns_.end())
            found->second.result = used[index];
    }
    estimate_predicates();
    if (fixed_ != nullptr && fixed_->kind == JoinKind::full)
        estimate_full_join();
    link_all();
    std::vector<bool> later(predicates_.size());
    add_nodes(plan, later);
}

// NOLINTNEXTLINE(misc-no-recursion)
JoinTree JoinGraph::add(const Plan& plan) {
    if (!is_open(plan))
        return add_relation(plan, nullptr);
    if (const auto* join = std::get_if<Join>(&plan.node)) {
        JoinTree tree;
        tree.sides.push_back(add(*plan.inputs[0]));
        const bool inner = join->kind == JoinKind::inner;
        tree.sides.push_back(inner ? add(*plan.inputs[1]) : add_relation(*plan.inputs[1], &plan));
        if (inner) {
            for (const JoinKey& key : join->keys)
                add_key(key);
            for (const Expression& condition : join->conditions)
                add_predicate(condition);
        } else if (join->kind == JoinKind::single && !has_one_partner(*join, *plan.inputs[1])) {
            // A second partner is an error. No row may be looked at that was left out before.
            relations_.back().needs = tables_of(tree.sides[0]);
        }
        mark_applied(plan);
        return tree;
    }
    JoinTree tree = add(*plan.inputs[0]);
    if (const auto* filter = std::get_if<Filter>(&plan.node)) {
        for (const Expression& condition : filter->conditions)
            add_predicate(condition);
        mark_applied(plan);
    }
    return tree;
}

void JoinGraph::mark_applied(const Plan& plan) {
    for (Predicate& predicate : predicates_) {
        if (predicate.applied_at == nullptr)
            predicate.applied_at = &plan;
    }
}

JoinTree JoinGraph::add_relation(const Plan& plan, const Plan* joined_by) {
    const std::size_t index = relations_.size();
    Relation relation;
    relation.plan = &plan;
    relation.joined_by = joined_by;
    relation.rows = estimator_.rows(plan);
    relation.table_rows = relation.rows;
    relation.one_row = gives_one_row(plan);
    relation.name = tables_in(plan);
    const auto is_used = [&](const std::string& name) {
        return std::ranges::any_of(relations_,
                                   [&](const Relation& other) { return same_name(other.name, name); });
    };
    const std::string name = relation.name;
    for (std::size_t number = 2; is_used(relation.name); ++number)
        relation.name = std::format("{}#{}", name, number);
    // Pruning takes away the columns that only a filter of the relation needs.
    const std::vector<bool> used = estimator_.used_above(plan);
    for (std::size_t place = 0; place < used.size(); ++place) {
        if (!used[place])
            continue;
        const PlanColumn& column = plan.columns[place];
        relation.table_rows = std::max(relation.table_rows, estimator_.facts(column.id).table_rows);
        relation.build_copy += cost::copy(column.type);
    }
    if (joined_by == nullptr) {
        add_columns(plan.columns, index);
    } else {
        for_each_expression(*joined_by, [&](const Expression& expression) {
            for_each_column(expression, [&](const Expression& column) {
                if (const auto found = columns_.find(column.index); found != columns_.end())
                    relation.needs.set(found->second.relation);
            });
        });
        RelationSet use = relation.needs;
        use.set(index);
        for_each_expression(*joined_by, [&](const Expression& expression) {
            for_each_column(expression, [&](const Expression& column) {
                if (const auto found = columns_.find(column.index); found != columns_.end())
                    found->second.joins_with.push_back(use);
            });
        });
        estimate_dependent(relation);
        const JoinKind kind = std::get<Join>(joined_by->node).kind;
        if (kind == JoinKind::mark) {
            add_columns({joined_by->columns.back()}, index);
        } else if (kind == JoinKind::left || kind == JoinKind::single) {
            add_columns(plan.columns, index);
        }
    }
    relations_.push_back(std::move(relation));
    return {.relation = index, .sides = {}};
}

void JoinGraph::add_columns(const std::vector<PlanColumn>& columns, std::size_t relation) {
    for (const PlanColumn& column : columns)
        columns_.emplace(column.id, Column{relation, cost::copy(column.type), false, {}, {}});
}

RelationSet JoinGraph::tables_of(const Expression& expression) const {
    RelationSet tables;
    for_each_column(expression, [&](const Expression& column) {
        if (const auto found = columns_.find(column.index); found != columns_.end())
            tables.set(found->second.relation);
    });
    return tables;
}

// NOLINTNEXTLINE(misc-no-recursion)
void JoinGraph::add_predicate(const Expression& condition) {
    if (condition.operation == Operation::logical_and && fixed_ == nullptr) {
        for (const Expression& argument : condition.arguments)
            add_predicate(argument);
        return;
    }
    Predicate predicate;
    predicate.condition = condition;
    predicate.tables = tables_of(condition);
    if (condition.operation == Operation::equal) {
        predicate.left = tables_of(condition.arguments[0]);
        predicate.right = tables_of(condition.arguments[1]);
        predicate.is_key =
            predicate.left.any() && predicate.right.any() && (predicate.left & predicate.right).none();
    }
    // Without a table it belongs to all rows, so also to those of the first relation.
    if (predicate.tables.none())
        predicate.tables.set(0);
    for_each_column(condition, [&](const Expression& column) {
        if (const auto found = columns_.find(column.index); found != columns_.end())
            found->second.uses.push_back(predicate.tables);
    });
    predicates_.push_back(std::move(predicate));
}

void JoinGraph::add_key(const JoinKey& key) {
    Expression condition;
    condition.operation = Operation::equal;
    condition.type = Type{TypeId::boolean};
    condition.where = {std::min(key.left.where.begin, key.right.where.begin),
                       std::max(key.left.where.end, key.right.where.end)};
    condition.arguments = {key.left, key.right};
    add_predicate(condition);
}

// ---- estimates

void JoinGraph::estimate_dependent(Relation& relation) {
    const Plan& plan = *relation.joined_by;
    const auto& join = std::get<Join>(plan.node);
    const bool pads = join.kind == JoinKind::left || join.kind == JoinKind::single;
    if (pads)
        estimator_.begin_side(*relation.plan);
    std::vector<std::pair<const Expression*, const Expression*>> keys;
    keys.reserve(join.keys.size() + 1);
    for (const JoinKey& key : join.keys)
        keys.emplace_back(&key.left, &key.right);
    if (join.member && join.member->operation == Operation::equal)
        keys.emplace_back(&join.member->arguments[0], &join.member->arguments[1]);
    double left_values = 1;
    double right_values = 1;
    double valid = 1;
    for (const auto& [left, right] : keys) {
        // Without statistics: every value of the right side comes once.
        const double known_right = estimator_.distinct_of(*right);
        const double right_distinct = known_right > 0 ? known_right : relation.table_rows;
        const double known_left = estimator_.distinct_of(*left);
        estimator_.note(known_left > 0 && known_right > 0 ? Basis::distinct : Basis::guess);
        right_values = std::min(right_values * right_distinct, most_rows);
        left_values = std::min(left_values * (known_left > 0 ? known_left : right_distinct), most_rows);
        valid *= 1 - estimator_.nulls_of(*left);
    }
    right_values = std::min(right_values, relation.table_rows);
    double share = 1;
    for (const Expression& condition : join.conditions) {
        share *= estimator_.share_of(std::span(&condition, 1));
        relation.condition_cost += cost::compute(condition);
    }
    if (join.member && join.member->operation != Operation::equal)
        share *= estimator_.share_of(std::span(&*join.member, 1));
    relation.basis = estimator_.take_basis();
    const double present =
        keys.empty() ? 1 : std::max(drawn(right_values, relation.rows, relation.table_rows), 1e-9);
    const double found =
        keys.empty() ? 1 : std::min(present / std::max(left_values, right_values), 1.0) * valid;
    const double partners = relation.rows / present;
    const double any = found * -std::expm1(partners * std::log1p(-std::min(share, 1 - 1e-9)));
    relation.keys = static_cast<double>(keys.size());
    const bool only_left =
        join.kind == JoinKind::semi || join.kind == JoinKind::anti || join.kind == JoinKind::mark;
    relation.pairs = only_left && join.conditions.empty() && !keys.empty() ? 0 : found * partners;
    switch (join.kind) {
    case JoinKind::semi:
        relation.factor = any;
        break;
    case JoinKind::anti:
        relation.factor = std::max(1 - any, least_left);
        break;
    case JoinKind::left:
        relation.factor = (found * partners * share) + (1 - any);
        break;
    default:
        break;
    }
    if (join.kind == JoinKind::mark)
        estimator_.change_facts(plan.columns.back().id) = {.distinct = 2, .truth = any};
    if (pads) {
        for (const PlanColumn& column : relation.plan->columns) {
            ColumnFacts& facts = estimator_.change_facts(column.id);
            facts.nulls = 1 - ((1 - facts.nulls) * any);
        }
    }
}

void JoinGraph::estimate_predicates() {
    std::vector<const Expression*> values;
    const auto number_of = [&](const Expression& side, const RelationSet& tables) {
        for (std::size_t index = 0; index < values.size(); ++index) {
            if (values[index]->same(side))
                return index;
        }
        values.push_back(&side);
        double rows = 1;
        for_each_table(tables, relations_.size(), [&](std::size_t table) {
            rows = std::min(rows * relations_[table].table_rows, most_rows);
        });
        value_rows_.push_back(rows);
        value_distinct_.push_back(std::min(estimator_.distinct_of(side), rows));
        value_nulls_.push_back(estimator_.nulls_of(side));
        return values.size() - 1;
    };
    std::map<std::pair<std::size_t, std::size_t>, std::vector<std::size_t>> same_tables;
    for (std::size_t index = 0; index < predicates_.size(); ++index) {
        Predicate& predicate = predicates_[index];
        if (!predicate.is_key) {
            predicate.cost = cost::compute(predicate.condition);
            predicate.share = std::max(estimator_.share_of(std::span(&predicate.condition, 1)), least_share);
            predicate.basis = estimator_.take_basis();
            continue;
        }
        const auto& sides = predicate.condition.arguments;
        predicate.left_value = number_of(sides[0], predicate.left);
        predicate.right_value = number_of(sides[1], predicate.right);
        const double left = value_distinct_[predicate.left_value];
        const double right = value_distinct_[predicate.right_value];
        const double smaller = smaller_side(predicate);
        predicate.basis = left > 0 && right > 0 ? Basis::distinct : Basis::guess;
        predicate.share = 1 / std::max({left > 0 ? left : smaller, right > 0 ? right : smaller, 1.0});
        if (predicate.left.count() == 1 && predicate.right.count() == 1) {
            std::pair<std::size_t, std::size_t> tables;
            for_each_table(predicate.left, relations_.size(),
                           [&](std::size_t table) { tables.first = table; });
            for_each_table(predicate.right, relations_.size(),
                           [&](std::size_t table) { tables.second = table; });
            if (tables.first > tables.second)
                std::swap(tables.first, tables.second);
            same_tables[tables].push_back(index);
        }
    }
    for (const auto& [tables, keys] : same_tables) {
        if (keys.size() < 2)
            continue;
        double first = 1;
        double second = 1;
        double apart = 1;
        for (const std::size_t index : keys) {
            const Predicate& predicate = predicates_[index];
            const bool straight = predicate.left.test(tables.first);
            const auto distinct = [&](std::size_t value) {
                return value_distinct_[value] > 0 ? value_distinct_[value] : smaller_side(predicate);
            };
            first = std::min(first * distinct(straight ? predicate.left_value : predicate.right_value),
                             most_rows);
            second = std::min(second * distinct(straight ? predicate.right_value : predicate.left_value),
                              most_rows);
            apart = std::max(apart * predicate.share, least_share);
        }
        first = std::min(first, relations_[tables.first].table_rows);
        second = std::min(second, relations_[tables.second].table_rows);
        RelationSet both;
        both.set(tables.first).set(tables.second);
        // Most of the time these are foreign keys, and the table with fewer combinations has each once.
        corrections_.push_back(
            {keys, both, std::max(1 / std::max(std::min(first, second), 1.0) / apart, 1.0)});
    }
}

/// Without statistics: the smaller table has each value once, unless it is only one row.
double JoinGraph::smaller_side(const Predicate& key) const {
    const double left = value_rows_[key.left_value];
    const double right = value_rows_[key.right_value];
    return std::min(left, right) > 1 ? std::min(left, right) : std::max(left, right);
}

void JoinGraph::estimate_full_join() {
    const double inner = rows(all());
    const double left = rows(RelationSet().set(0));
    const double right = rows(RelationSet().set(1));
    // Partners are spread over the rows as if by chance.
    full_rows_ = std::max(inner + (left * std::exp(-inner / left)) + (right * std::exp(-inner / right)), 1.0);
}

double JoinGraph::rows(const RelationSet& tables, const std::vector<bool>* later) const {
    if (full_rows_ && tables.count() == relations_.size())
        return *full_rows_;
    double rows = 1;
    const auto multiply = [&](double factor) { rows = std::clamp(rows * factor, least_share, most_rows); };
    for_each_table(tables, relations_.size(), [&](std::size_t index) {
        const Relation& relation = relations_[index];
        multiply(relation.joined_by == nullptr ? relation.rows : relation.factor);
    });
    // Values that have to be equal, directly or through others, form groups. Each group
    // has as many values as its smallest member, and the others add nothing.
    std::vector<std::size_t> parents;
    for (std::size_t index = 0; index < predicates_.size(); ++index) {
        const Predicate& predicate = predicates_[index];
        if (!contains(tables, predicate.tables) || (later != nullptr && (*later)[index]))
            continue;
        if (!predicate.is_key) {
            multiply(predicate.share);
            continue;
        }
        if (parents.empty()) {
            parents.resize(value_distinct_.size());
            std::ranges::iota(parents, std::size_t{0});
        }
        parents[root_of(parents, predicate.left_value)] = root_of(parents, predicate.right_value);
    }
    if (!parents.empty()) {
        std::vector<double> least(parents.size(), most_rows);
        std::vector<double> table_rows(parents.size(), most_rows);
        std::vector<std::size_t> members(parents.size());
        for (std::size_t value = 0; value < parents.size(); ++value) {
            const std::size_t root = root_of(parents, value);
            ++members[root];
            if (value_rows_[value] > 1)
                table_rows[root] = std::min(table_rows[root], value_rows_[value]);
        }
        for (std::size_t value = 0; value < parents.size(); ++value) {
            const std::size_t root = root_of(parents, value);
            if (members[root] < 2)
                continue;
            const double distinct = std::max(value_distinct_[value] > 0 ? value_distinct_[value]
                                             : value_rows_[value] > 1   ? table_rows[root]
                                                                        : 1,
                                             1.0);
            least[root] = std::min(least[root], distinct);
            multiply((1 - value_nulls_[value]) / distinct);
        }
        for (std::size_t value = 0; value < parents.size(); ++value) {
            if (members[value] >= 2 && parents[value] == value)
                multiply(least[value]);
        }
    }
    for (const Correction& correction : corrections_) {
        const bool done = later == nullptr || std::ranges::none_of(correction.keys, [&](std::size_t key) {
                              return (*later)[key];
                          });
        if (contains(tables, correction.tables) && done)
            multiply(correction.factor);
    }
    return std::max(rows, 1.0);
}

double JoinGraph::copy_cost(const RelationSet& tables, const RelationSet& checked) const {
    double cost = 0;
    const auto outside = [](const RelationSet& done) {
        return [&](const RelationSet& use) { return !contains(done, use); };
    };
    for (const auto& [id, column] : columns_) {
        if (!tables.test(column.relation))
            continue;
        if (column.result || std::ranges::any_of(column.uses, outside(checked)) ||
            std::ranges::any_of(column.joins_with, outside(tables)))
            cost += column.copy;
    }
    return cost;
}

// ---- which joins are possible

RelationSet JoinGraph::all() const {
    RelationSet tables;
    for (std::size_t index = 0; index < relations_.size(); ++index)
        tables.set(index);
    return tables;
}

bool JoinGraph::is_whole(const RelationSet& tables) const {
    bool whole = true;
    bool any = false;
    for_each_table(tables, relations_.size(), [&](std::size_t index) {
        any = any || relations_[index].joined_by == nullptr;
        whole = whole && contains(tables, relations_[index].needs);
    });
    return whole && any;
}

const JoinGraph::Relation* JoinGraph::dependent(const RelationSet& tables) const {
    if (tables.count() != 1)
        return nullptr;
    const Relation* found = nullptr;
    for_each_table(tables, relations_.size(), [&](std::size_t index) { found = &relations_[index]; });
    return found != nullptr && found->joined_by != nullptr ? found : nullptr;
}

bool JoinGraph::can_join(const RelationSet& left, const RelationSet& right) const {
    if ((left & right).any() || !is_whole(left))
        return false;
    const Relation* relation = dependent(right);
    return relation != nullptr ? contains(left, relation->needs) : is_whole(right);
}

bool JoinGraph::are_linked(const RelationSet& left, const RelationSet& right) const {
    if (dependent(right) != nullptr)
        return true;
    // With at most one row on a side there are no more pairs than rows.
    bool left_is_row = true;
    bool right_is_row = true;
    bool linked = false;
    for_each_table(left, relations_.size(), [&](std::size_t index) {
        left_is_row = left_is_row && relations_[index].one_row;
        linked = linked || (links_[index] & right).any();
    });
    for_each_table(right, relations_.size(),
                   [&](std::size_t index) { right_is_row = right_is_row && relations_[index].one_row; });
    return linked || left_is_row || right_is_row;
}

void JoinGraph::link_all() {
    const std::size_t count = relations_.size();
    links_.resize(count);
    const auto link = [&](RelationSet tables) {
        // With a relation come the ones that it needs. Later ones need earlier ones.
        for (std::size_t index = count; index-- > 0;) {
            if (tables.test(index))
                tables |= relations_[index].needs;
        }
        for_each_table(tables, count, [&](std::size_t index) { links_[index] |= tables; });
    };
    for (const Predicate& predicate : predicates_)
        link(predicate.tables);
    for (std::size_t index = 0; index < count; ++index) {
        if (relations_[index].needs.any())
            link(RelationSet().set(index));
    }
    // Parts that no condition connects have to make all pairs somewhere. Any place is allowed then.
    std::vector<std::size_t> parts(count);
    std::ranges::iota(parts, std::size_t{0});
    for (std::size_t index = 0; index < count; ++index) {
        for_each_table(links_[index], count,
                       [&](std::size_t other) { parts[root_of(parts, other)] = root_of(parts, index); });
    }
    const auto stands_alone = [&](std::size_t index) {
        return links_[index].none() && (relations_[index].one_row || relations_[index].joined_by != nullptr);
    };
    for (std::size_t a = 0; a < count; ++a) {
        for (std::size_t b = 0; b < count; ++b) {
            if (root_of(parts, a) != root_of(parts, b) && !stands_alone(a) && !stands_alone(b))
                links_[a].set(b);
        }
    }
}

// ---- costs

double JoinGraph::join_cost(const RelationSet& left, const RelationSet& right) const {
    const RelationSet both = left | right;
    cost::JoinSize size{.probe = rows(left), .output = rows(both)};
    if (const Relation* relation = dependent(right)) {
        const JoinKind kind = std::get<Join>(relation->joined_by->node).kind;
        size.build = relation->rows;
        size.keys = relation->keys;
        size.pairs = size.probe * relation->pairs;
        size.build_copy = relation->build_copy;
        size.condition = relation->condition_cost;
        size.output_copy = kind == JoinKind::left || kind == JoinKind::single ? copy_cost(both, left) : 0;
        return cost::join(size);
    }
    size.build = rows(right);
    size.build_copy = copy_cost(right);
    size.output_copy = copy_cost(both);
    double share = 1;
    for (const Predicate& predicate : predicates_) {
        if (!contains(both, predicate.tables) || contains(left, predicate.tables) ||
            contains(right, predicate.tables))
            continue;
        const bool is_key =
            predicate.is_key && ((contains(left, predicate.left) && contains(right, predicate.right)) ||
                                 (contains(left, predicate.right) && contains(right, predicate.left)));
        if (is_key) {
            ++size.keys;
        } else {
            share *= predicate.share;
            size.condition += predicate.cost;
        }
    }
    size.pairs = inner_pairs(size, share);
    return cost::join(size);
}

double JoinGraph::inner_pairs(const cost::JoinSize& size, double share) {
    const double all = std::min(size.probe * size.build, most_rows);
    return size.keys > 0 ? std::min(size.output / std::max(share, least_share), all) : all;
}

// NOLINTNEXTLINE(misc-no-recursion)
RelationSet JoinGraph::tables_of(const JoinTree& tree) {
    if (tree.sides.empty())
        return RelationSet().set(tree.relation);
    return tables_of(tree.sides[0]) | tables_of(tree.sides[1]);
}

// NOLINTNEXTLINE(misc-no-recursion)
double JoinGraph::cost(const JoinTree& tree) const {
    if (tree.sides.empty())
        return 0;
    return cost(tree.sides[0]) + cost(tree.sides[1]) +
           join_cost(tables_of(tree.sides[0]), tables_of(tree.sides[1]));
}

// ---- the steps of the plan

// NOLINTNEXTLINE(misc-no-recursion)
RelationSet JoinGraph::add_nodes(const Plan& plan, std::vector<bool>& later) {
    const auto relation = std::ranges::find(relations_, &plan, &Relation::plan);
    if (relation != relations_.end())
        return RelationSet().set(static_cast<std::size_t>(relation - relations_.begin()));
    const std::size_t place = nodes_.size();
    nodes_.push_back({&plan, {}, {}, later});
    for (std::size_t index = 0; index < predicates_.size(); ++index) {
        if (predicates_[index].applied_at == &plan)
            later[index] = true;
    }
    const RelationSet left = add_nodes(*plan.inputs[0], later);
    RelationSet right;
    if (plan.inputs.size() > 1)
        right = add_nodes(*plan.inputs[1], later);
    for (std::size_t index = 0; index < predicates_.size(); ++index) {
        if (predicates_[index].applied_at == &plan)
            later[index] = false;
    }
    nodes_[place].left = left;
    nodes_[place].right = right;
    return left | right;
}

StepEstimate JoinGraph::estimate(const Node& node) const {
    StepEstimate step{.rows = rows(node.left | node.right, &node.later)};
    if (node.right.any())
        step.nanoseconds = join_cost(node.left, node.right);
    const PlanText* texts = estimator_.texts();
    double left = step.rows;
    for (const Predicate& predicate : predicates_) {
        if (predicate.applied_at == node.plan)
            left /= std::max(predicate.share, least_share);
    }
    for (const Predicate& predicate : predicates_) {
        if (predicate.applied_at != node.plan)
            continue;
        step.basis = std::max(step.basis, predicate.basis);
        if (node.right.none())
            step.nanoseconds += std::min(left, most_rows) * predicate.cost;
        left *= predicate.share;
        if (texts != nullptr)
            step.notes.push_back({texts->text(predicate.condition), predicate.share, predicate.basis});
    }
    if (const Relation* relation = dependent(node.right)) {
        step.basis = relation->basis;
        const JoinKind kind = std::get<Join>(relation->joined_by->node).kind;
        if (texts != nullptr && (kind == JoinKind::semi || kind == JoinKind::anti))
            step.notes.push_back({texts->line(*node.plan).text, relation->factor, relation->basis});
    }
    return step;
}

// NOLINTNEXTLINE(misc-no-recursion)
std::string JoinGraph::to_text(const JoinTree& tree) const {
    if (tree.sides.empty())
        return quoted(relations_[tree.relation].name);
    std::string_view sign = "⋈";
    if (const Relation* relation = dependent(tables_of(tree.sides[1]))) {
        switch (std::get<Join>(relation->joined_by->node).kind) {
        case JoinKind::left:
        case JoinKind::single:
            sign = "⟕";
            break;
        case JoinKind::semi:
            sign = "⋉";
            break;
        case JoinKind::anti:
            sign = "▷";
            break;
        default:
            sign = "⟕?";
            break;
        }
    } else if (fixed_ != nullptr && fixed_->kind == JoinKind::full) {
        sign = "⟗";
    }
    // The signs begin with this byte, so names with it are quoted.
    return std::format("({} {} {})", to_text(tree.sides[0]), sign, to_text(tree.sides[1]));
}

} // namespace quarry::opt

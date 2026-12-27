#include "engine/opt/optimiser.hpp"

#include "engine/opt/failure.hpp"
#include "engine/opt/rewrite.hpp"

#include <algorithm>
#include <cstdint>
#include <format>
#include <map>
#include <utility>

namespace quarry::opt {

namespace {

using namespace bind;
using Clock = std::chrono::steady_clock;

bool fails(const Plan& step) {
    bool found = false;
    for_each_expression(step, [&](const Expression& expression) { found = found || can_fail(expression); });
    if (const auto* join = std::get_if<Join>(&step.node))
        return found || join->kind == JoinKind::single;
    if (const auto* aggregate = std::get_if<Aggregate>(&step.node)) {
        for (const AggregateCall& call : aggregate->calls)
            found = found || sum_can_fail(call);
    }
    return found;
}

// NOLINTNEXTLINE(misc-no-recursion)
bool any_fails(const Plan& plan) {
    return fails(plan) ||
           std::ranges::any_of(plan.inputs, [](const PlanPtr& input) { return any_fails(*input); });
}

bool same_columns(const std::vector<PlanColumn>& a, const std::vector<PlanColumn>& b) {
    return std::ranges::equal(a, b, {}, &PlanColumn::id, &PlanColumn::id);
}

/// Puts the joins of a plan in order, from the bottom to the top.
constexpr std::string_view order_stays =
    "A LIMIT without ORDER BY takes the first rows, and a step can fail for some rows. Another order could "
    "cause an error that the query does not have.";

class Orderer {
  public:
    Orderer(const Settings& settings, const Evaluate& evaluate, const PlanText* texts)
        : settings_(settings), estimator_(evaluate, settings.statistics), texts_(texts) {}

    Result<PlanPtr> run(PlanPtr plan) {
        for (const std::string& text : settings_.join_orders) {
            QUARRY_TRY(order, WrittenOrder::read(text));
            forced_.push_back({std::move(order), text, false});
        }
        estimator_.begin(*plan);
        QUARRY_ASSIGN(plan, order_columns(std::move(plan), {}));
        for (const Forced& forced : forced_) {
            if (!forced.used && any_joins_) {
                return fail(ErrorCode::binding,
                            std::format("no joins of this query have exactly the tables of {}", forced.text),
                            "EXPLAIN (ORDERS) lists orders of the query");
            }
        }
        return plan;
    }
    std::vector<JoinReport> take_reports() { return std::move(reports_); }
    /// The time for the reports, which is no part of the decisions.
    [[nodiscard]] std::chrono::nanoseconds report_time() const { return report_time_; }

  private:
    /// Who looks at the rows of a step.
    struct Above {
        bool fails = false;   // a step above can fail
        bool limited = false; // a LIMIT takes the first rows, whichever these are
        bool fixed = false;   // which rows come first may not change
    };
    struct Forced {
        WrittenOrder order;
        std::string text;
        bool used;
    };

    /// For a step whose columns are known by their position: the end of the plan or a part of a UNION ALL.
    // NOLINTNEXTLINE(misc-no-recursion)
    Result<PlanPtr> order_columns(PlanPtr plan, Above above) {
        const std::vector<PlanColumn> columns = plan->columns;
        QUARRY_ASSIGN(plan, order(std::move(plan), above));
        update(*plan);
        if (settings_.rules.prune_columns)
            prune_columns(*plan, columns);
        if (same_columns(plan->columns, columns))
            return plan;
        Project project;
        for (const PlanColumn& column : columns)
            project.expressions.push_back(make_column(column));
        return make_plan(std::move(project), std::move(plan), columns);
    }

    /// The steps that pass on columns get those that their inputs have now.
    // NOLINTNEXTLINE(misc-no-recursion)
    static void update(Plan& plan) {
        if (std::holds_alternative<UnionAll>(plan.node))
            return;
        for (const PlanPtr& input : plan.inputs)
            update(*input);
        update_columns(plan);
    }

    // NOLINTNEXTLINE(misc-no-recursion)
    Result<PlanPtr> order(PlanPtr plan, Above above) {
        if (JoinGraph::begins_at(*plan)) {
            above.fixed = above.fixed || (above.limited && (above.fails || any_fails(*plan)));
            // The inputs first: their estimates are needed, and they stay as they are from then on.
            QUARRY_CHECK(order_relations(*plan, above));
            if (!above.fixed)
                return order_joins(std::move(plan));
            QUARRY_CHECK(keep_order(*plan));
            return plan;
        }
        if (std::holds_alternative<Sort>(plan->node) || std::holds_alternative<Aggregate>(plan->node)) {
            // Both take all rows, but a LIMIT above can still see which of them came first.
            above.fixed = above.fixed || (above.limited && above.fails);
            above.limited = false;
        }
        if (std::holds_alternative<Limit>(plan->node))
            above.limited = true;
        above.fails = above.fails || fails(*plan);
        const bool positions = std::holds_alternative<UnionAll>(plan->node);
        for (PlanPtr& input : plan->inputs)
            QUARRY_ASSIGN(input, positions ? order_columns(std::move(input), above)
                                           : order(std::move(input), above));
        return plan;
    }

    Result<PlanPtr> order_joins(PlanPtr plan) {
        const JoinGraph graph(*plan, estimator_);
        any_joins_ = true;
        OrderChoice choice;
        if (const Forced* const forced = find_forced(graph)) {
            QUARRY_ASSIGN(choice.tree, forced->order.tree(graph));
            choice.algorithm = OrderAlgorithm::forced;
            choice.nanoseconds = graph.cost(choice.tree);
            if (settings_.explain) {
                const auto begin = Clock::now();
                QUARRY_TRY(free, choose_order(graph, listed_orders, settings_.cancel));
                report_time_ += Clock::now() - begin;
                choice.best = std::move(free.best);
                choice.considered = free.considered;
                choice.exhaustive = free.exhaustive;
            }
        } else {
            QUARRY_ASSIGN(choice,
                          choose_order(graph, settings_.explain ? listed_orders : 0, settings_.cancel));
            report_time_ += choice.listing;
        }
        write_down([&] { report(graph, choice); });
        std::vector<PlanColumn> needed;
        const std::vector<bool> used = estimator_.used_above(*plan);
        for (std::size_t index = 0; index < used.size(); ++index) {
            if (used[index])
                needed.push_back(plan->columns[index]);
        }
        if (graph.fixed() == nullptr) {
            plan = build_joins(graph, choice.tree, std::move(plan));
        } else if (choice.tree != graph.written()) {
            std::swap(plan->inputs[0], plan->inputs[1]);
            for (JoinKey& key : std::get<Join>(plan->node).keys)
                std::swap(key.left, key.right);
            update_columns(*plan);
        }
        // Joins above copy what is left.
        if (settings_.rules.prune_columns)
            prune_columns(*plan, needed);
        return plan;
    }

    // NOLINTNEXTLINE(misc-no-recursion)
    Result<void> order_relations(Plan& plan, Above above) {
        above.fails = above.fails || fails(plan);
        const auto* join = std::get_if<Join>(&plan.node);
        const bool fixed = join != nullptr && JoinGraph::is_fixed(plan);
        for (std::size_t index = 0; index < plan.inputs.size(); ++index) {
            PlanPtr& input = plan.inputs[index];
            const bool more = !fixed && (join == nullptr || join->kind == JoinKind::inner || index == 0);
            if (more && JoinGraph::is_open(*input)) {
                QUARRY_CHECK(order_relations(*input, above));
            } else {
                QUARRY_ASSIGN(input, order(std::move(input), above));
            }
        }
        return {};
    }

    /// The order that somebody wants for these joins. If other joins have the same tables, each gets its own
    /// as long as there are any left.
    Forced* find_forced(const JoinGraph& graph) {
        Forced* found = nullptr;
        for (Forced& one : forced_) {
            if ((found == nullptr || (found->used && !one.used)) && one.order.fits(graph))
                found = &one;
        }
        if (found != nullptr)
            found->used = true;
        return found;
    }

    Result<void> keep_order(const Plan& plan) {
        any_joins_ = true;
        if (!forced_.empty()) {
            const JoinGraph graph(plan, estimator_);
            if (const Forced* const forced = find_forced(graph)) {
                QUARRY_TRY_CONST(tree, forced->order.tree(graph));
                if (tree != graph.written()) {
                    return fail(
                        ErrorCode::binding,
                        std::format("the joins have to stay in the order {}", graph.to_text(graph.written())),
                        std::string(order_stays));
                }
            }
        }
        write_down([&] {
            const JoinGraph graph(plan, estimator_);
            OrderChoice choice;
            choice.tree = graph.written();
            choice.nanoseconds = graph.cost(choice.tree);
            choice.algorithm = OrderAlgorithm::written;
            report(graph, choice);
            reports_.back().note = order_stays;
        });
        return {};
    }

    /// Calls `function` if somebody wants the reports.
    template <class Function>
    void write_down(Function function) {
        if (!settings_.explain)
            return;
        const auto begin = Clock::now();
        function();
        report_time_ += Clock::now() - begin;
    }

    void report(const JoinGraph& graph, const OrderChoice& choice) {
        JoinReport report;
        for (const JoinGraph::Relation& relation : graph.relations()) {
            JoinReport::Relation entry{.name = relation.name,
                                       .table = std::string(table_of(*relation.plan)),
                                       .step = texts_->line(*relation.plan).text,
                                       .table_rows = relation.table_rows,
                                       .rows = relation.rows,
                                       .dependent = relation.joined_by != nullptr,
                                       .needs = {}};
            for (std::size_t index = 0; index < graph.relations().size(); ++index) {
                if (relation.needs.test(index))
                    entry.needs.push_back(graph.relations()[index].name);
            }
            report.relations.push_back(std::move(entry));
        }
        for (const JoinGraph::Predicate& predicate : graph.predicates())
            report.conditions.push_back(
                {texts_->text(predicate.condition), predicate.share, predicate.basis});
        report.algorithm = name_of(choice.algorithm);
        report.exhaustive = choice.exhaustive;
        report.considered = choice.considered;
        const double limit = choice.nanoseconds;
        const auto add = [&](const JoinTree& tree) {
            OrderReport order;
            order.order = graph.to_text(tree);
            order.nanoseconds = graph.cost(tree);
            order.most_rows = most_rows(graph, tree, true);
            order.chosen = report.orders.empty();
            order.written = tree == graph.written();
            if (!order.chosen)
                order.reason = reason_against(graph, tree, choice.tree);
            if (!order.chosen && order.nanoseconds <= limit && choice.algorithm != OrderAlgorithm::forced)
                order.reason.insert(0, "It costs the same, and the first one that was found stays. ");
            report.orders.push_back(std::move(order));
        };
        add(choice.tree);
        report.orders.front().reason = chosen_because(choice);
        bool written = choice.tree == graph.written();
        for (const JoinTree& tree : choice.best) {
            if (tree == choice.tree ||
                (same_joins(tree, choice.tree) && choice.algorithm != OrderAlgorithm::forced))
                continue;
            add(tree);
            written = written || tree == graph.written();
        }
        if (!written)
            add(graph.written());
        if (graph.fixed() != nullptr) {
            report.note =
                graph.fixed()->kind == JoinKind::full
                    ? "A full join keeps the rows of both sides, so it stays between its two sides."
                    : "A condition of this join can fail. It has to see the same rows as in the query, so "
                      "the join stays between its two sides.";
        }
        reports_.push_back(std::move(report));
    }

    /// The name of the table if there is only one, or an empty text.
    static std::string_view table_of(const Plan& plan) {
        const Plan* step = &plan;
        while (step->inputs.size() == 1 && !std::holds_alternative<bind::Aggregate>(step->node))
            step = step->inputs[0].get();
        const auto* const scan = std::get_if<Scan>(&step->node);
        return scan == nullptr ? "" : std::string_view(scan->table->name);
    }

    static std::string chosen_because(const OrderChoice& choice) {
        switch (choice.algorithm) {
        case OrderAlgorithm::dynamic_programming:
            return choice.considered > 1 ? std::format("The cheapest of {:.0f} orders.", choice.considered)
                                         : "There is no other order.";
        case OrderAlgorithm::greedy:
            return std::format(
                "With more than {} tables the join with the fewest rows comes next, again and again. "
                "This is cheaper than the order of the query, but perhaps not the cheapest one.",
                max_searched_relations);
        case OrderAlgorithm::written:
            return "The order of the query.";
        case OrderAlgorithm::forced:
            break;
        }
        return "It was asked for.";
    }

    // NOLINTNEXTLINE(misc-no-recursion)
    static double most_rows(const JoinGraph& graph, const JoinTree& tree, bool top) {
        if (tree.sides.empty())
            return 0;
        const double own = top ? 0 : graph.rows(JoinGraph::tables_of(tree));
        return std::max(
            {own, most_rows(graph, tree.sides[0], false), most_rows(graph, tree.sides[1], false)});
    }

    const Settings& settings_;
    Estimator estimator_;
    const PlanText* texts_;
    std::vector<Forced> forced_;
    std::vector<JoinReport> reports_;
    std::chrono::nanoseconds report_time_{};
    bool any_joins_ = false;
};

// ---- what a rule has changed

/// Where each condition is, by its text.
struct Place {
    std::string where;
    SourceRange range;
    bool is_key;
};
using Places = std::multimap<std::string, Place>;

class Changes {
  public:
    explicit Changes(const PlanText& texts) : texts_(texts) {}

    // NOLINTNEXTLINE(misc-no-recursion)
    void add_places(const Plan& plan, Places& places) const {
        const auto add = [&](const Expression& condition, const std::string& where, bool is_key) {
            places.emplace(texts_.text(condition), Place{where, condition.where, is_key});
        };
        if (const auto* filter = std::get_if<Filter>(&plan.node)) {
            for (const Expression& condition : filter->conditions)
                add(condition, "above " + name(*plan.inputs[0]), false);
        }
        if (const auto* join = std::get_if<Join>(&plan.node)) {
            for (const JoinKey& key : join->keys) {
                Expression equal;
                equal.operation = Operation::equal;
                equal.arguments = {key.left, key.right};
                equal.where = {std::min(key.left.where.begin, key.right.where.begin),
                               std::max(key.left.where.end, key.right.where.end)};
                const std::string straight = texts_.text(equal);
                std::swap(equal.arguments[0], equal.arguments[1]);
                add(equal, "in " + name(plan), true);
                places.emplace(straight, Place{"in " + name(plan), equal.where, true});
            }
            for (const Expression& condition : join->conditions)
                add(condition, "in " + name(plan), false);
        }
        for (const PlanPtr& input : plan.inputs)
            add_places(*input, places);
    }

    [[nodiscard]] static std::vector<RuleChange> moved(const Places& before, const Places& after) {
        std::vector<RuleChange> changes;
        for (auto entry = after.begin(); entry != after.end(); entry = after.upper_bound(entry->first)) {
            const auto& [text, place] = *entry;
            const auto known = before.equal_range(text);
            const auto stays = [&](const auto& other) {
                return other.second.where == place.where && other.second.is_key == place.is_key;
            };
            if (std::any_of(known.first, known.second, stays) || seen(changes, place.range))
                continue;
            if (place.is_key) {
                changes.push_back({std::format("{} is a key {}", text, place.where), place.range});
            } else if (known.first == known.second) {
                changes.push_back({std::format("{} is new {}", text, place.where), place.range});
            } else {
                changes.push_back(
                    {std::format("{} went from {} to {}", text, known.first->second.where, place.where),
                     place.range});
            }
        }
        std::ranges::sort(changes, {}, [](const RuleChange& change) { return change.where->begin; });
        return changes;
    }

    /// Which steps are gone or new, for a change that nothing else describes. There is always one
    /// if the plans are different.
    [[nodiscard]] static std::vector<RuleChange> steps(const std::vector<PlanLine>& before,
                                                       const std::vector<PlanLine>& after) {
        std::map<std::string_view, std::ptrdiff_t> added;
        for (const PlanLine& line : before)
            --added[line.text];
        for (const PlanLine& line : after)
            ++added[line.text];
        std::vector<RuleChange> changes;
        for (const auto& [text, number] : added) {
            if (number != 0)
                changes.push_back({std::format("The step {} is {}", text, number > 0 ? "new" : "gone"), {}});
        }
        if (changes.empty())
            changes.push_back({"The same steps have another order", {}});
        return changes;
    }

    /// The expressions of the plan in a fixed order.
    // NOLINTNEXTLINE(misc-no-recursion)
    void add_expressions(const Plan& plan, std::vector<RuleChange>& expressions) const {
        for_each_expression(plan, [&](const Expression& expression) {
            expressions.push_back({texts_.text(expression), expression.where});
        });
        for (const PlanPtr& input : plan.inputs)
            add_expressions(*input, expressions);
    }

    // NOLINTNEXTLINE(misc-no-recursion)
    void add_scans(const Plan& plan, std::vector<std::pair<std::string, std::size_t>>& scans) const {
        if (const auto* scan = std::get_if<Scan>(&plan.node))
            scans.emplace_back(scan->alias, scan->columns.size());
        for (const PlanPtr& input : plan.inputs)
            add_scans(*input, scans);
    }

    // NOLINTNEXTLINE(misc-no-recursion)
    void add_sorts(const Plan& plan, std::vector<RuleChange>& changes) const {
        if (const auto* sort = std::get_if<Sort>(&plan.node); sort != nullptr && sort->most)
            changes.push_back({std::format("The sort keeps the first {} rows and not all", *sort->most), {}});
        for (const PlanPtr& input : plan.inputs)
            add_sorts(*input, changes);
    }

  private:
    static bool seen(const std::vector<RuleChange>& changes, const SourceRange& range) {
        // A key is listed with its sides in both orders.
        return std::ranges::any_of(changes, [&](const RuleChange& change) {
            return change.where == range && change.text.contains(" is a key ");
        });
    }

    // NOLINTNEXTLINE(misc-no-recursion)
    [[nodiscard]] std::string name(const Plan& plan) const {
        if (const auto* scan = std::get_if<Scan>(&plan.node))
            return "the scan of " + scan->alias;
        if (std::holds_alternative<Filter>(plan.node))
            return name(*plan.inputs[0]);
        std::string text = "the " + std::string(texts_.line(plan).operation);
        if (std::holds_alternative<Join>(plan.node)) {
            text += " of ";
            add_tables(*plan.inputs[0], text);
            text += " and ";
            add_tables(*plan.inputs[1], text);
        }
        return text;
    }

    // NOLINTNEXTLINE(misc-no-recursion)
    static void add_tables(const Plan& plan, std::string& text) {
        if (const auto* scan = std::get_if<Scan>(&plan.node))
            text += (text.empty() || text.ends_with(' ') ? "" : ", ") + scan->alias;
        for (const PlanPtr& input : plan.inputs)
            add_tables(*input, text);
    }

    const PlanText& texts_;
};

// NOLINTNEXTLINE(misc-no-recursion)
void add_estimates(const Plan& plan, Estimator& estimator, std::vector<StepEstimate>& estimates) {
    estimator.rows(plan);
    estimates.push_back(*estimator.find(plan));
    for (const PlanPtr& input : plan.inputs)
        add_estimates(*input, estimator, estimates);
}

class Optimiser {
  public:
    Optimiser(PlanPtr plan, const Settings& settings, const Evaluate& evaluate)
        : plan_(std::move(plan)), settings_(settings), evaluate_(evaluate) {
        if (settings.explain) {
            texts_.emplace(*plan_);
            result_.decisions.written = texts_->lines(*plan_);
        }
    }

    Result<Optimised> run() {
        if (!settings_.rules.join_order && !settings_.join_orders.empty()) {
            return fail(ErrorCode::binding,
                        std::format("the order {} was asked for, but the rule join-order is off",
                                    settings_.join_orders.front()),
                        "leave out one of the two");
        }
        for (const RuleInfo& rule : all_rules()) {
            if (settings_.cancel.should_stop())
                return cancelled();
            QUARRY_CHECK(apply(rule));
        }
        QUARRY_CHECK(check_depth(*plan_));
        if (texts_) {
            texts_->add(*plan_);
            result_.lines = texts_->lines(*plan_);
            Estimator estimator(evaluate_, settings_.statistics, &*texts_);
            estimator.begin(*plan_);
            add_estimates(*plan_, estimator, result_.estimates);
        }
        result_.plan = std::move(plan_);
        return std::move(result_);
    }

  private:
    Result<void> apply(const RuleInfo& rule) {
        const bool enabled = settings_.rules.*rule.enabled;
        RuleReport report{.rule = &rule, .enabled = enabled, .changes = {}, .before = {}, .after = {}};
        if (enabled) {
            State before;
            if (texts_)
                before = state();
            const auto begin = Clock::now();
            QUARRY_CHECK(change(rule));
            report.time = Clock::now() - begin - std::exchange(report_time_, {});
            result_.decisions.time += report.time;
            if (texts_) {
                texts_->add(*plan_);
                State after = state();
                const auto same = [](const PlanLine& a, const PlanLine& b) {
                    return a.text == b.text && a.depth == b.depth;
                };
                if (!std::ranges::equal(before.lines, after.lines, same)) {
                    report.changes = compare(rule, before, after);
                    if (report.changes.empty())
                        report.changes = Changes::steps(before.lines, after.lines);
                    report.before = std::move(before.lines);
                    report.after = std::move(after.lines);
                }
            }
        }
        if (texts_)
            result_.decisions.rules.push_back(std::move(report));
        return {};
    }

    Result<void> change(const RuleInfo& rule) {
        if (rule.enabled == &Rules::fold_constants) {
            fold_constants(*plan_, evaluate_);
        } else if (rule.enabled == &Rules::common_conditions) {
            split_common_conditions(*plan_);
        } else if (rule.enabled == &Rules::move_conditions) {
            QUARRY_ASSIGN(plan_, move_conditions(std::move(plan_)));
        } else if (rule.enabled == &Rules::prune_columns) {
            prune_columns(*plan_, plan_->columns);
        } else if (rule.enabled == &Rules::join_order) {
            // The search looks at joins with recursion, so the depth has to be right already.
            QUARRY_CHECK(check_depth(*plan_));
            Orderer orderer(settings_, evaluate_, texts_ ? &*texts_ : nullptr);
            QUARRY_ASSIGN(plan_, orderer.run(std::move(plan_)));
            result_.decisions.joins = orderer.take_reports();
            report_time_ = orderer.report_time();
        } else {
            limit_sorts(*plan_);
        }
        return {};
    }

    /// What the reports compare.
    struct State {
        std::vector<PlanLine> lines;
        std::vector<RuleChange> expressions;
        std::vector<std::pair<std::string, std::size_t>> scans;
        Places places;
    };
    /// They are there if the decisions are wanted.
    [[nodiscard]] const PlanText& texts() const {
        return *texts_; // NOLINT(bugprone-unchecked-optional-access)
    }
    [[nodiscard]] State state() const {
        State state{texts().lines(*plan_), {}, {}, {}};
        const Changes changes(texts());
        changes.add_expressions(*plan_, state.expressions);
        changes.add_scans(*plan_, state.scans);
        changes.add_places(*plan_, state.places);
        return state;
    }

    [[nodiscard]] std::vector<RuleChange> compare(const RuleInfo& rule, const State& before,
                                                  const State& after) const {
        std::vector<RuleChange> changes;
        if (rule.enabled == &Rules::fold_constants) {
            // The same expressions in the same order, except for conditions that are gone.
            std::size_t next = 0;
            for (const RuleChange& old : before.expressions) {
                const bool stays =
                    next < after.expressions.size() && after.expressions[next].where == old.where;
                if (!stays) {
                    changes.push_back({old.text + " is always true", old.where});
                    continue;
                }
                if (after.expressions[next].text != old.text)
                    changes.push_back({old.text + " became " + after.expressions[next].text, old.where});
                ++next;
            }
        } else if (rule.enabled == &Rules::common_conditions || rule.enabled == &Rules::move_conditions) {
            changes = Changes::moved(before.places, after.places);
        } else if (rule.enabled == &Rules::prune_columns) {
            for (std::size_t index = 0; index < before.scans.size(); ++index) {
                const auto& [table, columns] = before.scans[index];
                if (after.scans[index].second != columns) {
                    changes.push_back({std::format("The scan of {} reads {} of {} columns", table,
                                                   after.scans[index].second, columns),
                                       {}});
                }
            }
        } else if (rule.enabled == &Rules::join_order) {
            for (const JoinReport& report : result_.decisions.joins) {
                const auto written = std::ranges::find(report.orders, true, &OrderReport::written);
                if (written != report.orders.end() && !written->chosen)
                    changes.push_back({written->order + " became " + report.orders.front().order, {}});
            }
        } else {
            Changes(texts()).add_sorts(*plan_, changes);
        }
        return changes;
    }

    PlanPtr plan_;
    const Settings& settings_;
    const Evaluate& evaluate_;
    std::optional<PlanText> texts_;
    std::chrono::nanoseconds report_time_{}; // of the last rule
    Optimised result_;
};

} // namespace

const std::array<RuleInfo, 6>& all_rules() {
    static constexpr std::array<RuleInfo, 6> rules = {{
        {"fold-constants", "Constant folding",
         "Computes what is the same for every row before the query runs.", &Rules::fold_constants},
        {"common-conditions", "Common conditions",
         "Takes conditions that all parts of an OR have in front of it.", &Rules::common_conditions},
        {"move-conditions", "Predicate pushdown",
         "Moves conditions down to the tables, and makes keys of joins from comparisons.",
         &Rules::move_conditions},
        {"prune-columns", "Projection pruning", "Reads only the columns that somebody uses.",
         &Rules::prune_columns},
        {"join-order", "Join order",
         "Chooses the order of the joins and the side for the hash table by their cost.", &Rules::join_order},
        {"top-rows", "Top rows", "Tells a sort how many rows a LIMIT needs.", &Rules::top_rows},
    }};
    return rules;
}

Result<Optimised> optimise(PlanPtr plan, const Settings& settings, const Evaluate& evaluate) {
    return Optimiser(std::move(plan), settings, evaluate).run();
}

} // namespace quarry::opt

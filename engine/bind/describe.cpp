#include "engine/bind/plan.hpp"
#include "engine/common/text.hpp"
#include "engine/sql/print.hpp"

#include <algorithm>
#include <format>
#include <map>
#include <set>
#include <string_view>
#include <utility>

namespace quarry::bind {

namespace {

std::string_view symbol(Operation operation) {
    switch (operation) {
    case Operation::add:
        return "+";
    case Operation::subtract:
    case Operation::days_between:
        return "-";
    case Operation::multiply:
        return "*";
    case Operation::divide:
        return "/";
    case Operation::modulo:
        return "%";
    case Operation::equal:
        return "=";
    case Operation::not_equal:
        return "<>";
    case Operation::less:
        return "<";
    case Operation::less_equal:
        return "<=";
    case Operation::greater:
        return ">";
    case Operation::greater_equal:
        return ">=";
    case Operation::logical_and:
        return "AND";
    case Operation::logical_or:
        return "OR";
    case Operation::like:
        return "LIKE";
    case Operation::concatenate:
        return "||";
    default:
        return "";
    }
}

std::string_view function(Operation operation) {
    switch (operation) {
    case Operation::absolute:
        return "abs";
    case Operation::round:
        return "round";
    case Operation::floor:
        return "floor";
    case Operation::ceiling:
        return "ceil";
    case Operation::square_root:
        return "sqrt";
    case Operation::coalesce:
        return "coalesce";
    case Operation::null_if:
        return "nullif";
    case Operation::length:
        return "length";
    case Operation::lower:
        return "lower";
    case Operation::upper:
        return "upper";
    case Operation::trim:
        return "trim";
    default:
        return "substring";
    }
}

std::string_view name(AggregateFunction function) {
    switch (function) {
    case AggregateFunction::sum:
        return "sum";
    case AggregateFunction::average:
        return "avg";
    case AggregateFunction::minimum:
        return "min";
    case AggregateFunction::maximum:
        return "max";
    default:
        return "count";
    }
}

std::string_view join_name(JoinKind kind) {
    switch (kind) {
    case JoinKind::inner:
        return "inner join";
    case JoinKind::left:
        return "left join";
    case JoinKind::full:
        return "full join";
    case JoinKind::semi:
        return "semi join";
    case JoinKind::anti:
        return "anti join";
    case JoinKind::single:
        return "single join";
    case JoinKind::mark:
        break;
    }
    return "mark join";
}

} // namespace

class PlanText::Printer {
  public:
    // ---- names of columns

    /// The inputs come first, because the name of a column can be made from theirs.
    void add_names(const Plan& plan) {
        for (const PlanPtr& input : plan.inputs)
            add_names(*input);
        const auto* scan = std::get_if<Scan>(&plan.node);
        const auto* project = std::get_if<Project>(&plan.node);
        const auto* aggregate = std::get_if<Aggregate>(&plan.node);
        for (std::size_t index = 0; index < plan.columns.size(); ++index) {
            const PlanColumn& column = plan.columns[index];
            // Without an alias the name of a column in the result is its text in the query.
            const bool has_alias = !column.name.empty() && !column.name.contains('(');
            if (names_.contains(column.id) && (!has_alias || !made_.contains(column.id)))
                continue;
            std::string text = column.name;
            if (scan != nullptr && used_.contains(text)) {
                text.insert(0, scan->alias + ".");
            } else if (text.empty() && project != nullptr) {
                text = write(project->expressions[index]);
            } else if (text.empty() && aggregate != nullptr) {
                const std::size_t groups = aggregate->groups.size();
                text = index < groups ? write(aggregate->groups[index])
                                      : write(aggregate->calls[index - groups]);
            }
            static constexpr std::size_t longest = 80;
            if (column.name.empty() && text.size() > longest)
                text = aggregate != nullptr && text.contains('(') ? text.substr(0, text.find('(')) + "(...)"
                                                                  : "";
            if (text.empty())
                text = "column";
            std::string unique = text;
            for (std::size_t number = 2; !used_.insert(unique).second; ++number)
                unique = std::format("{}#{}", text, number);
            // An alias is better than a formula, also if a later step gives it.
            if (has_alias)
                made_.erase(column.id);
            else
                made_.insert(column.id);
            names_.insert_or_assign(column.id, std::move(unique));
        }
    }

  private:
    [[nodiscard]] std::string name_of(std::size_t id) const {
        const auto found = names_.find(id);
        return found == names_.end() ? std::format("column {}", id) : found->second;
    }

    // ---- expressions

    [[nodiscard]] std::string list(const std::vector<Expression>& expressions, std::string_view between,
                                   std::size_t begin = 0) const {
        std::string text;
        for (std::size_t index = begin; index < expressions.size(); ++index) {
            if (index > begin)
                text += between;
            text += write(expressions[index]);
        }
        return text;
    }

    /// Like `write`, with parentheses if there is an operator.
    [[nodiscard]] std::string part(const Expression& expression) const {
        const bool open =
            !symbol(expression.operation).empty() || expression.operation == Operation::between ||
            expression.operation == Operation::in_list || expression.operation == Operation::is_null ||
            expression.operation == Operation::logical_not || expression.operation == Operation::add_days ||
            expression.operation == Operation::add_interval;
        return open ? "(" + write(expression) + ")" : write(expression);
    }

    [[nodiscard]] static std::string constant(const Expression& expression) {
        std::string text = to_text(expression.value, 0);
        if (!expression.value.is_valid(0))
            return "NULL";
        switch (expression.type.id) {
        case TypeId::varchar: {
            std::string quoted = "'";
            for (const char character : text)
                quoted += character == '\'' ? "''" : std::string(1, character);
            return quoted + "'";
        }
        case TypeId::date:
            return "DATE '" + text + "'";
        case TypeId::timestamp:
            return "TIMESTAMP '" + text + "'";
        default:
            return text;
        }
    }

    [[nodiscard]] std::string choice(const Expression& expression) const {
        const bool match = expression.operation == Operation::match;
        const auto& arguments = expression.arguments;
        std::string text = "CASE";
        if (match)
            text += " " + write(arguments[0]);
        for (std::size_t index = match ? 1 : 0; index + 1 < arguments.size(); index += 2)
            text += " WHEN " + write(arguments[index]) + " THEN " + write(arguments[index + 1]);
        return text + " ELSE " + write(arguments.back()) + " END";
    }

  public:
    // NOLINTNEXTLINE(misc-no-recursion)
    [[nodiscard]] std::string write(const Expression& expression) const {
        const auto& arguments = expression.arguments;
        if (const std::string_view sign = symbol(expression.operation); !sign.empty())
            return std::format("{} {} {}", part(arguments[0]), sign, part(arguments[1]));
        switch (expression.operation) {
        case Operation::constant:
            return constant(expression);
        case Operation::column:
            return name_of(expression.index);
        case Operation::cast:
            return std::format("CAST({} AS {})", write(arguments[0]), expression.type.to_string());
        case Operation::negate:
            return "-" + part(arguments[0]);
        case Operation::logical_not:
            return "NOT " + part(arguments[0]);
        case Operation::is_null:
            return part(arguments[0]) + " IS NULL";
        case Operation::between:
            return std::format("{} BETWEEN {} AND {}", part(arguments[0]), part(arguments[1]),
                               part(arguments[2]));
        case Operation::in_list:
            return std::format("{} IN ({})", part(arguments[0]), list(arguments, ", ", 1));
        case Operation::choose:
        case Operation::match:
            return choice(expression);
        case Operation::extract:
            return std::format("EXTRACT({} FROM {})", sql::name(expression.field), write(arguments[0]));
        case Operation::add_days:
            return std::format("{} {} {}", part(arguments[0]), expression.count < 0 ? "-" : "+",
                               part(arguments[1]));
        case Operation::add_interval:
            return std::format("{} + INTERVAL '{}' {}", part(arguments[0]), expression.count,
                               sql::name(expression.field));
        case Operation::round:
            return std::format("round({}, {})", write(arguments[0]), expression.count);
        default:
            return std::format("{}({})", function(expression.operation), list(arguments, ", "));
        }
    }

  private:
    [[nodiscard]] std::string write(const AggregateCall& call) const {
        return std::format("{}({}{})", name(call.function), call.distinct ? "DISTINCT " : "",
                           call.argument ? write(*call.argument) : "*");
    }

    // ---- steps

    [[nodiscard]] std::string conditions(const std::vector<Expression>& expressions) const {
        std::string text;
        for (const Expression& expression : expressions)
            text += (text.empty() ? "" : " AND ") +
                    (expressions.size() == 1 ? write(expression) : part(expression));
        return text;
    }

    [[nodiscard]] std::string columns(const Plan& plan) const {
        std::string text;
        for (const PlanColumn& column : plan.columns)
            text += (text.empty() ? "" : ", ") + name_of(column.id);
        return text;
    }

    [[nodiscard]] std::string write_project(const Plan& plan, const Project& project) const {
        std::string text = "project ";
        for (std::size_t index = 0; index < project.expressions.size(); ++index) {
            const std::string value = write(project.expressions[index]);
            const std::string name = name_of(plan.columns[index].id);
            text += (index == 0 ? "" : ", ") + value + (value == name ? "" : " AS " + name);
        }
        return project.expressions.empty() ? "project nothing" : text;
    }

    [[nodiscard]] std::string write_aggregate(const Plan& plan, const Aggregate& aggregate) const {
        if (aggregate.calls.empty())
            return "distinct " + list(aggregate.groups, ", ");
        std::string text = "aggregate ";
        for (std::size_t index = 0; index < aggregate.calls.size(); ++index) {
            text += (index == 0 ? "" : ", ") + write(aggregate.calls[index]);
            const std::size_t id = plan.columns[aggregate.groups.size() + index].id;
            if (!made_.contains(id))
                text += " AS " + name_of(id);
        }
        return aggregate.groups.empty() ? text : text + " by " + list(aggregate.groups, ", ");
    }

    [[nodiscard]] std::string write_sort(const Sort& sort) const {
        std::string text = "sort by ";
        for (std::size_t index = 0; index < sort.keys.size(); ++index) {
            const SortKey& key = sort.keys[index];
            text += (index == 0 ? "" : ", ") + name_of(key.column) + (key.descending ? " DESC" : "") +
                    (key.nulls_first ? " NULLS FIRST" : "");
        }
        return sort.most ? std::format("{}, top {}", text, *sort.most) : text;
    }

    [[nodiscard]] std::string write_join(const Join& join) const {
        const bool pairs = join.kind == JoinKind::inner && join.keys.empty() && join.conditions.empty();
        std::string text(pairs ? "cross join" : join_name(join.kind));
        for (std::size_t index = 0; index < join.keys.size(); ++index) {
            text += (index == 0 ? " on " : " AND ") + part(join.keys[index].left) + " = " +
                    part(join.keys[index].right);
        }
        if (!join.conditions.empty())
            text += " if " + conditions(join.conditions);
        return join.member ? text + " in " + write(*join.member) : text;
    }

  public:
    [[nodiscard]] std::string step(const Plan& plan) const {
        if (const auto* scan = std::get_if<Scan>(&plan.node)) {
            const std::string alias = same_name(scan->alias, scan->table->name) ? "" : " AS " + scan->alias;
            return std::format("scan {}{}{}{}", scan->table->name, alias, plan.columns.empty() ? "" : ": ",
                               columns(plan));
        }
        if (const auto* filter = std::get_if<Filter>(&plan.node))
            return "filter " + conditions(filter->conditions);
        if (const auto* project = std::get_if<Project>(&plan.node))
            return write_project(plan, *project);
        if (const auto* aggregate = std::get_if<Aggregate>(&plan.node))
            return write_aggregate(plan, *aggregate);
        if (const auto* sort = std::get_if<Sort>(&plan.node))
            return write_sort(*sort);
        if (const auto* join = std::get_if<Join>(&plan.node))
            return write_join(*join);
        if (const auto* limit = std::get_if<Limit>(&plan.node)) {
            return (limit->count ? std::format("limit {}", *limit->count) : std::string("no limit")) +
                   (limit->offset > 0 ? std::format(" offset {}", limit->offset) : "");
        }
        return std::holds_alternative<OneRow>(plan.node) ? "one row" : "union all";
    }

  private:
    std::map<std::size_t, std::string> names_;
    std::set<std::string> used_;
    std::set<std::size_t> made_; // columns without an alias
};

namespace {

std::string_view operation_of(const Plan& plan) {
    struct Names {
        std::string_view operator()(const OneRow& /*step*/) const { return "one row"; }
        std::string_view operator()(const Scan& /*step*/) const { return "scan"; }
        std::string_view operator()(const Filter& /*step*/) const { return "filter"; }
        std::string_view operator()(const Project& /*step*/) const { return "project"; }
        std::string_view operator()(const Aggregate& step) const {
            return step.calls.empty() ? "distinct" : "aggregate";
        }
        std::string_view operator()(const Sort& /*step*/) const { return "sort"; }
        std::string_view operator()(const Limit& /*step*/) const { return "limit"; }
        std::string_view operator()(const UnionAll& /*step*/) const { return "union all"; }
        std::string_view operator()(const Join& step) const {
            const bool pairs = step.kind == JoinKind::inner && step.keys.empty() && step.conditions.empty();
            return pairs ? "cross join" : join_name(step.kind);
        }
    };
    return std::visit(Names(), plan.node);
}

std::vector<SourceRange> places_of(const Plan& plan) {
    std::vector<SourceRange> places;
    for_each_expression(plan, [&](const Expression& expression) { places.push_back(expression.where); });
    if (const auto* scan = std::get_if<Scan>(&plan.node))
        places.push_back(scan->where);
    if (const auto* limit = std::get_if<Limit>(&plan.node))
        places.push_back(limit->where);
    if (const auto* join = std::get_if<Join>(&plan.node))
        places.push_back(join->where);
    if (const auto* sort = std::get_if<Sort>(&plan.node)) {
        for (const SortKey& key : sort->keys)
            places.push_back(key.where);
    }
    if (const auto* aggregate = std::get_if<Aggregate>(&plan.node)) {
        for (const AggregateCall& call : aggregate->calls)
            places.push_back(call.where);
    }
    std::erase_if(places, [](const SourceRange& place) { return place.begin >= place.end; });
    // The longest one that begins at a place comes first, so what it contains follows it.
    std::ranges::sort(places, [](const SourceRange& a, const SourceRange& b) {
        return a.begin != b.begin ? a.begin < b.begin : a.end > b.end;
    });
    std::uint32_t end = 0;
    std::erase_if(places, [&](const SourceRange& place) {
        const bool inside = place.end <= end;
        end = std::max(end, place.end);
        return inside;
    });
    return places;
}

// NOLINTNEXTLINE(misc-no-recursion)
void add_lines(const PlanText& texts, const Plan& plan, std::size_t depth, std::vector<PlanLine>& lines) {
    lines.push_back(texts.line(plan));
    lines.back().depth = depth;
    for (const PlanPtr& input : plan.inputs)
        add_lines(texts, *input, depth + 1, lines);
}

} // namespace

PlanText::PlanText(const Plan& plan) : printer_(std::make_unique<Printer>()) { add(plan); }
PlanText::~PlanText() = default;
PlanText::PlanText(PlanText&&) noexcept = default;
PlanText& PlanText::operator=(PlanText&&) noexcept = default;

void PlanText::add(const Plan& plan) { printer_->add_names(plan); }

std::string PlanText::text(const Expression& expression) const { return printer_->write(expression); }

PlanLine PlanText::line(const Plan& step) const {
    return {operation_of(step), printer_->step(step), 0, places_of(step)};
}

std::vector<PlanLine> PlanText::lines(const Plan& plan) const {
    std::vector<PlanLine> lines;
    add_lines(*this, plan, 0, lines);
    return lines;
}

} // namespace quarry::bind

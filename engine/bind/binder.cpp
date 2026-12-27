#include "engine/bind/binder.hpp"

#include "engine/bind/query_binder.hpp"
#include "engine/bind/unnest.hpp"
#include "engine/common/text.hpp"
#include "engine/sql/parser.hpp"

#include <algorithm>
#include <deque>
#include <format>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <utility>

namespace quarry::bind {

namespace {

constexpr Type boolean{TypeId::boolean};
constexpr Type integer{TypeId::integer};

/// The first `count` columns, unchanged.
PlanPtr keep_first(PlanPtr input, std::size_t count) {
    if (input->columns.size() == count)
        return input;
    Project project;
    std::vector<PlanColumn> columns(input->columns.begin(),
                                    input->columns.begin() + static_cast<std::ptrdiff_t>(count));
    for (const PlanColumn& column : columns)
        project.expressions.push_back(make_column(column));
    return make_plan(std::move(project), std::move(input), std::move(columns));
}

Result<void> check_length(std::size_t length, std::string_view what, SourceRange where) {
    if (length <= max_list)
        return {};
    return fail(ErrorCode::limit, std::format("{} has more than {} expressions", what, max_list), {}, where);
}

/// If the expression is a number like in ORDER BY 2, the position from 0.
Result<std::optional<std::size_t>> position(const sql::Expression& expression, std::size_t count,
                                            std::string_view clause) {
    const auto* literal = std::get_if<sql::Literal>(&expression.node);
    if (literal == nullptr || literal->kind != sql::LiteralKind::integer)
        return std::nullopt;
    const auto value = read_value<std::int32_t>(literal->text, Type{TypeId::integer});
    if (!value || *value < 1 || static_cast<std::size_t>(*value) > count) {
        return fail(
            ErrorCode::binding,
            std::format("{} {} is no column of the result, which has {}", clause, literal->text, count), {},
            expression.where);
    }
    return static_cast<std::size_t>(*value) - 1;
}

Result<std::optional<std::uint64_t>> row_count(const sql::ExpressionPtr& expression,
                                               std::string_view clause) {
    if (!expression)
        return std::nullopt;
    const auto* literal = std::get_if<sql::Literal>(&expression->node);
    if (literal != nullptr && literal->kind == sql::LiteralKind::integer) {
        const auto value = read_value<std::int64_t>(literal->text, Type{TypeId::bigint});
        if (value && *value >= 0)
            return static_cast<std::uint64_t>(*value);
    }
    return fail(ErrorCode::unsupported, std::format("{} needs a whole number that is not negative", clause),
                {}, expression->where);
}

/// The first of the expressions with this hash that is the same. Comparing all of
/// them takes too long for thousands of long expressions.
template <class Get>
std::optional<std::size_t> find_same(const std::multimap<std::uint64_t, std::size_t>& places,
                                     std::uint64_t hash, const Expression& expression, Get get) {
    const auto [begin, end] = places.equal_range(hash);
    const auto found =
        std::find_if(begin, end, [&](const auto& place) { return expression.same(get(place.second)); });
    return found == end ? std::nullopt : std::optional(found->second);
}

/// Turns expressions over the input of an aggregation into ones over its result.
class Lifter {
  public:
    /// `groups` are the columns of the result with the values of `expressions`. The
    /// columns in `kept` and those with a number below `first` mean the same above.
    Lifter(const std::vector<Expression>& expressions, const std::vector<PlanColumn>& groups,
           std::set<std::size_t> kept, std::size_t first, const Scope& scope)
        : expressions_(expressions), groups_(groups), kept_(std::move(kept)), first_(first), scope_(scope) {
        for (std::size_t index = 0; index < expressions.size(); ++index)
            places_.emplace(expressions[index].hash(), index);
    }

    Result<void> lift(Expression& expression) {
        nodes_.clear();
        measure(expression);
        next_ = 0;
        return replace(expression);
    }
    Result<void> lift(std::vector<Subquery>& subqueries) {
        for (Subquery& subquery : subqueries) {
            for (Expression& condition : subquery.join.conditions)
                QUARRY_CHECK(lift(condition));
            if (auto& member = subquery.join.member)
                QUARRY_CHECK(lift(*member));
        }
        return {};
    }

  private:
    struct Node {
        std::uint64_t hash = 0;
        std::size_t end = 0; // the number of the node after this one and everything below it
    };

    /// Numbers the nodes from the top to the bottom.
    std::uint64_t measure(const Expression& expression) {
        const std::size_t number = nodes_.size();
        nodes_.emplace_back();
        std::vector<std::uint64_t> hashes;
        hashes.reserve(expression.arguments.size());
        for (const Expression& argument : expression.arguments)
            hashes.push_back(measure(argument));
        nodes_[number] = {expression.hash_with(hashes), nodes_.size()};
        return nodes_[number].hash;
    }

    Result<void> replace(Expression& expression) {
        const Node node = nodes_[next_++];
        const auto group =
            find_same(places_, node.hash, expression,
                      [&](std::size_t index) -> const Expression& { return expressions_[index]; });
        if (group) {
            next_ = node.end;
            expression = make_column(groups_[*group], expression.where);
            return {};
        }
        if (expression.operation == Operation::column) {
            if (expression.index < first_ || kept_.contains(expression.index))
                return {};
            const auto found = std::ranges::find(scope_.columns, expression.index, &Scope::Entry::id);
            const std::string name = found == scope_.columns.end() ? "a subquery" : found->name;
            return fail(
                ErrorCode::binding, std::format("{} has many values for each group", name),
                std::format("add {} to GROUP BY, or use an aggregate function like min({})", name, name),
                expression.where);
        }
        for (Expression& argument : expression.arguments)
            QUARRY_CHECK(replace(argument));
        return {};
    }

    const std::vector<Expression>& expressions_;
    std::multimap<std::uint64_t, std::size_t> places_;
    const std::vector<PlanColumn>& groups_;
    std::set<std::size_t> kept_;
    std::size_t first_;
    const Scope& scope_;
    std::vector<Node> nodes_;
    std::size_t next_ = 0;
};

/// The parts of a AND b AND c.
std::vector<const sql::Expression*> split(const sql::Expression& condition) {
    std::vector<const sql::Expression*> parts;
    std::vector<const sql::Expression*> open = {&condition};
    while (!open.empty()) {
        const sql::Expression* const part = open.back();
        open.pop_back();
        const auto* binary = std::get_if<sql::Binary>(&part->node);
        if (binary != nullptr && binary->op == sql::BinaryOperator::logical_and) {
            open.push_back(binary->right.get());
            open.push_back(binary->left.get());
        } else {
            parts.push_back(part);
        }
    }
    return parts;
}

template <class Item>
Result<void> expand(const sql::Star& star, const Scope& scope, SourceRange where, std::vector<Item>& items) {
    const std::size_t before = items.size();
    for (const Scope::Entry& entry : scope.columns) {
        if (star.table ? !same_name(star.table->text, entry.table) : entry.only_qualified)
            continue;
        items.push_back({make_column(entry.id, entry.type, where), entry.name});
    }
    if (items.size() > before)
        return {};
    if (star.table) {
        return fail(ErrorCode::binding, std::format("there is no table {} in this query", star.table->text),
                    {}, star.table->where);
    }
    return fail(ErrorCode::binding, "SELECT * needs a FROM", {}, where);
}

/// Whether the condition is the mark of the subquery itself, or NOT of it.
std::optional<JoinKind> filters_by(const Expression& condition, const Subquery& subquery) {
    if (!subquery.mark || *subquery.uses != 1)
        return std::nullopt;
    const bool negated = condition.operation == Operation::logical_not;
    const Expression& value = negated ? condition.arguments[0] : condition;
    if (value.operation != Operation::column || value.index != subquery.mark->id)
        return std::nullopt;
    return negated ? JoinKind::anti : JoinKind::semi;
}

} // namespace

Result<void> QueryBinder::check_level(SourceRange where, std::size_t more) const {
    if (levels_ + more <= sql::max_depth)
        return {};
    return fail(
        ErrorCode::limit,
        std::format("expressions and queries inside of each other have more than {} levels", sql::max_depth),
        {}, where);
}

Result<void> QueryBinder::count_part(SourceRange where) {
    if (++parts_ <= max_parts)
        return {};
    return fail(ErrorCode::limit, std::format("the query uses more than {} tables and subqueries", max_parts),
                "a table of WITH counts each time it is used; CREATE TABLE AS keeps a result", where);
}

Result<PlanPtr> QueryBinder::query(const sql::Query& query, const Scope* outer, const CommonTables* tables,
                                   bool keep_null) {
    // A query needs about as much of the stack as this many levels of an expression.
    const Level level(*this, levels_ == 0 ? 0 : 10);
    QUARRY_CHECK(check_level(query.where));
    std::deque<CommonTables> own;
    for (const sql::CommonTable& table : query.with) {
        for (const CommonTables& other : own) {
            if (same_name(other.table->name.text, table.name.text)) {
                return fail(ErrorCode::binding, std::format("WITH has two tables {}", table.name.text), {},
                            table.name.where);
            }
        }
        own.push_back({&table, own.empty() ? tables : &own.back(), outer});
    }
    QUARRY_TRY(plan, body(query, outer, own.empty() ? tables : &own.back(), keep_null));
    // A mistake in a table that nobody uses is still a mistake.
    for (auto table = own.rbegin(); table != own.rend(); ++table) {
        if (!table->used) {
            Scope around;
            around.tables = &*table;
            QUARRY_CHECK(named_table(table->table->name, sql::TableReference{}, around));
        }
    }
    return plan;
}

Result<PlanPtr> QueryBinder::body(const sql::Query& query, const Scope* outer, const CommonTables* tables,
                                  bool keep_null) {
    QUARRY_CHECK(check_length(query.order_by.size(), "ORDER BY", query.where));
    PlanPtr plan;
    if (query.selects.size() == 1) {
        QUARRY_ASSIGN(plan, select(query.selects[0], query.order_by, outer, tables, keep_null));
    } else {
        QUARRY_ASSIGN(plan, union_all(query, outer, tables));
    }
    QUARRY_TRY_CONST(count, row_count(query.limit, "LIMIT"));
    QUARRY_TRY_CONST(offset, row_count(query.offset, "OFFSET"));
    if (!count && !offset)
        return plan;
    auto columns = plan->columns;
    SourceRange where = query.limit ? query.limit->where : query.offset->where;
    if (query.offset) {
        where.begin = std::min(where.begin, query.offset->where.begin);
        where.end = std::max(where.end, query.offset->where.end);
    }
    return make_plan(Limit{count, offset.value_or(0), where}, std::move(plan), std::move(columns));
}

PlanPtr QueryBinder::add_subqueries(PlanPtr plan, std::vector<Subquery> subqueries) {
    for (Subquery& subquery : subqueries) {
        plan = make_join(std::move(subquery.join), std::move(plan), std::move(subquery.plan),
                         std::move(subquery.mark));
    }
    return plan;
}

Result<std::vector<QueryBinder::Condition>> QueryBinder::bind_conditions(const sql::Expression& condition,
                                                                         ExpressionBinder binder) {
    std::vector<Condition> result;
    const std::vector<const sql::Expression*> parts = split(condition);
    for (const sql::Expression* const part : parts) {
        std::vector<Subquery> subqueries;
        ExpressionBinder one{binder.queries, binder.scope,           binder.clause,
                             subqueries,     binder.aggregates,      binder.argument_subqueries,
                             binder.aliases, binder.known_subqueries};
        QUARRY_TRY(value, one.bind_condition(*part, parts.size() == 1 ? binder.clause : "AND"));
        result.push_back({std::move(value), std::move(subqueries)});
    }
    return result;
}

PlanPtr QueryBinder::add_conditions(PlanPtr plan, std::vector<Condition> conditions) {
    std::vector<Expression> open;
    for (Condition& condition : conditions) {
        if (condition.subqueries.empty()) {
            open.push_back(std::move(condition.value));
            continue;
        }
        plan = make_filter(std::move(plan), std::exchange(open, {}));
        Subquery& last = condition.subqueries.back();
        const auto kind = filters_by(condition.value, last);
        if (kind) {
            last.join.kind = *kind;
            last.mark.reset();
            // Only true counts here, and then a comparison is a condition like any other.
            if (last.join.member && *kind == JoinKind::semi) {
                last.join.conditions.push_back(std::move(*last.join.member));
                last.join.member.reset();
            }
        } else {
            open.push_back(std::move(condition.value));
        }
        plan = add_subqueries(std::move(plan), std::move(condition.subqueries));
    }
    return make_filter(std::move(plan), std::move(open));
}

Result<Expression> QueryBinder::subquery(const sql::Expression& expression, ExpressionBinder& binder) {
    QUARRY_CHECK(count_part(expression.where));
    const SourceRange where = expression.where;
    // Gives the mark if the kind of the join is `mark`.
    const auto add = [&](Unnested from, std::optional<Expression> member) {
        Subquery result{std::move(from.plan), Join{}, std::nullopt, std::make_shared<int>(1)};
        result.join.kind = from.kind;
        result.join.conditions = std::move(from.conditions);
        result.join.member = std::move(member);
        result.join.where = where;
        if (from.kind == JoinKind::mark)
            result.mark = PlanColumn{ids_.take(), "mark", boolean};
        Expression mark = result.mark ? make_column(*result.mark, where) : Expression{};
        binder.subqueries.push_back(std::move(result));
        return mark;
    };
    if (const auto* exists = std::get_if<sql::Exists>(&expression.node)) {
        const std::size_t first = ids_.next();
        QUARRY_TRY(plan, query(*exists->query, &binder.scope, binder.scope.tables, true));
        QUARRY_TRY(result, unnest_exists(std::move(plan), first, ids_));
        const bool is_mark = result.kind == JoinKind::mark;
        Expression value = std::move(result.value);
        Expression mark = add(std::move(result), std::nullopt);
        return is_mark ? std::move(mark) : std::move(value);
    }

    std::vector<Expression> sides;
    const auto* in = std::get_if<sql::InQuery>(&expression.node);
    if (in != nullptr) {
        QUARRY_TRY(operand, binder.bind(*in->operand));
        sides.push_back(std::move(operand));
    }
    const sql::Query& inner = in != nullptr ? *in->query : *std::get<sql::ScalarQuery>(expression.node).query;
    const std::size_t first = ids_.next();
    QUARRY_TRY(plan, query(inner, &binder.scope, binder.scope.tables, true));
    if (plan->columns.size() != 1) {
        return fail(ErrorCode::binding,
                    std::format("a subquery that is used as a value needs one column and not {}",
                                plan->columns.size()),
                    {}, where);
    }
    if (in == nullptr) {
        QUARRY_TRY(result, unnest_scalar(std::move(plan), first, ids_));
        Expression value = std::move(result.value);
        value.where = where;
        add(std::move(result), std::nullopt);
        return value;
    }

    QUARRY_TRY(members, unnest_members(std::move(plan), first, ids_));
    sides.push_back(std::move(members.query.value));
    sides[1].where = where;
    QUARRY_CHECK(unify_to_compare(sides));
    Expression same = make(Operation::equal, boolean, where, std::move(sides));
    if (members.query.kind == JoinKind::mark) {
        same = add(std::move(members.query), std::move(same));
    } else {
        add(std::move(members.query), std::nullopt);
        if (members.exists) {
            std::vector<Expression> arguments;
            arguments.push_back(std::move(*members.exists));
            arguments.push_back(std::move(same));
            arguments.push_back(make_constant(Vector::constant(boolean, std::uint8_t{0}), where));
            same = make(Operation::choose, boolean, where, std::move(arguments));
        }
    }
    return in->negated ? make(Operation::logical_not, boolean, where, std::move(same)) : std::move(same);
}

Result<PlanPtr> QueryBinder::union_all(const sql::Query& query, const Scope* outer,
                                       const CommonTables* tables) {
    auto result = std::make_unique<Plan>();
    result->node = UnionAll{};
    for (const sql::Select& part : query.selects) {
        QUARRY_TRY(input, select(part, {}, outer, tables, true));
        if (result->inputs.empty()) {
            result->columns = input->columns;
        } else if (input->columns.size() != result->columns.size()) {
            return fail(ErrorCode::binding,
                        std::format("the parts of UNION ALL have {} and {} columns", result->columns.size(),
                                    input->columns.size()),
                        {}, part.range);
        }
        for (std::size_t index = 0; index < input->columns.size(); ++index) {
            Type& type = result->columns[index].type;
            const auto common = common_type(type, input->columns[index].type);
            if (!common) {
                return fail(ErrorCode::binding,
                            std::format("column {} of the parts of UNION ALL is {} and {}", index + 1,
                                        type.to_string(), input->columns[index].type.to_string()),
                            "use CAST to give both the same type", part.range);
            }
            type = *common;
        }
        result->inputs.push_back(std::move(input));
    }
    for (PlanColumn& column : result->columns) {
        if (column.type.is(TypeId::null))
            column.type = Type{TypeId::integer};
    }
    for (PlanColumn& column : result->columns)
        column.id = ids_.take();
    for (PlanPtr& input : result->inputs) {
        if (std::ranges::equal(input->columns, result->columns, {}, &PlanColumn::type, &PlanColumn::type))
            continue;
        Project project;
        std::vector<PlanColumn> columns;
        for (std::size_t index = 0; index < result->columns.size(); ++index) {
            const PlanColumn& from = input->columns[index];
            const Type& type = result->columns[index].type;
            QUARRY_TRY(value, cast(make_column(from, query.where), type, query.where));
            project.expressions.push_back(std::move(value));
            columns.push_back({from.type == type ? from.id : ids_.take(), from.name, type});
        }
        input = make_plan(std::move(project), std::move(input), std::move(columns));
    }
    if (query.order_by.empty())
        return result;

    Scope scope;
    scope.outer = outer;
    scope.tables = tables;
    std::vector<Item> items;
    for (const PlanColumn& column : result->columns) {
        scope.columns.push_back({"", column.name, column.id, column.type});
        items.push_back({make_column(column, query.where), column.name});
    }
    std::vector<Subquery> subqueries;
    ExpressionBinder binder{*this, scope, "ORDER BY of a UNION ALL", subqueries};
    const std::size_t visible = items.size();
    std::vector<OrderKey> keys;
    for (const sql::OrderItem& item : query.order_by) {
        QUARRY_TRY(place, position(*item.expression, visible, "ORDER BY"));
        if (place) {
            keys.push_back({*place, &item});
            continue;
        }
        QUARRY_TRY(value, binder.bind(*item.expression));
        const auto same = std::ranges::find_if(result->columns, [&](const PlanColumn& column) {
            return value.operation == Operation::column && value.index == column.id;
        });
        if (same != result->columns.end()) {
            keys.push_back({static_cast<std::size_t>(same - result->columns.begin()), &item});
            continue;
        }
        if (value.type.is(TypeId::null))
            QUARRY_ASSIGN(value, cast(std::move(value), integer));
        keys.push_back({items.size(), &item});
        items.push_back({std::move(value), ""});
    }
    PlanPtr plan = add_subqueries(std::move(result), std::move(subqueries));
    if (items.size() > visible || plan->columns.size() > visible)
        plan = project(std::move(plan), std::move(items));
    return keep_first(sort(std::move(plan), keys), visible);
}

PlanPtr QueryBinder::sort(PlanPtr input, const std::vector<OrderKey>& keys) {
    if (keys.empty())
        return input;
    Sort node;
    for (const auto& [position, item] : keys) {
        node.keys.push_back({input->columns[position].id, item->descending, item->nulls_first.value_or(false),
                             item->expression->where});
    }
    auto columns = input->columns;
    return make_plan(std::move(node), std::move(input), std::move(columns));
}

PlanPtr QueryBinder::project(PlanPtr input, std::vector<Item> items) {
    Project node;
    std::vector<PlanColumn> columns;
    std::set<std::size_t> used;
    for (Item& item : items) {
        // A column keeps its number, but only once: names are looked up by the number, so
        // two columns with the same one would get the same name in the next SELECT.
        const bool plain = item.value.operation == Operation::column && used.insert(item.value.index).second;
        columns.push_back({plain ? item.value.index : ids_.take(), std::move(item.name), item.value.type});
        node.expressions.push_back(std::move(item.value));
    }
    return make_plan(std::move(node), std::move(input), std::move(columns));
}

/// The text of an expression on one line.
std::string QueryBinder::title(const sql::Expression& expression) const {
    if (const auto* column = std::get_if<sql::ColumnName>(&expression.node))
        return column->column.text;
    std::string result;
    const std::string_view text =
        text_.substr(expression.where.begin, expression.where.end - expression.where.begin);
    for (const char character : text) {
        const bool space = character == ' ' || character == '\n' || character == '\r' || character == '\t';
        if (!space) {
            result += character;
        } else if (!result.ends_with(' ')) {
            result += ' ';
        }
    }
    return result;
}

Result<QueryBinder::Tables> QueryBinder::from(const sql::Select& select, const Scope& around) {
    if (select.from.empty())
        return Tables{make_plan(OneRow{}, nullptr, {}), {}};
    QUARRY_TRY(result, table(*select.from[0], around));
    for (std::size_t index = 1; index < select.from.size(); ++index) {
        QUARRY_TRY(next, table(*select.from[index], around));
        QUARRY_ASSIGN(result, join_on(sql::Join{sql::JoinKind::cross, nullptr, nullptr, nullptr, {}},
                                      std::move(result), std::move(next), around));
    }
    return result;
}

Result<QueryBinder::Tables> QueryBinder::table(const sql::TableReference& reference, const Scope& around) {
    if (const auto* node = std::get_if<sql::Join>(&reference.node))
        return join(*node, reference.where, around);
    if (const auto* node = std::get_if<sql::NamedTable>(&reference.node))
        return named_table(node->name, reference, around);
    QUARRY_CHECK(count_part(reference.where));
    Tables result;
    QUARRY_ASSIGN(result.plan, query(*std::get<sql::DerivedTable>(reference.node).query, around.outer,
                                     around.tables, false));
    return name_columns(std::move(result.plan), reference.alias ? reference.alias->text : "", {}, reference);
}

Result<QueryBinder::Tables> QueryBinder::name_columns(PlanPtr plan, const std::string& name,
                                                      const std::vector<sql::Name>& first,
                                                      const sql::TableReference& reference) {
    for (const std::vector<sql::Name>* const names : {&first, &reference.column_aliases}) {
        if (names->size() > plan->columns.size()) {
            return fail(ErrorCode::binding, std::format("{} has only {} columns", name, plan->columns.size()),
                        {}, (*names)[plan->columns.size()].where);
        }
    }
    Tables result;
    for (std::size_t index = 0; index < plan->columns.size(); ++index) {
        const PlanColumn& column = plan->columns[index];
        const std::string& title = index < reference.column_aliases.size()
                                       ? reference.column_aliases[index].text
                                   : index < first.size() ? first[index].text
                                                          : column.name;
        result.columns.push_back({name, title, column.id, column.type});
    }
    result.plan = std::move(plan);
    return result;
}

Result<QueryBinder::Tables>
QueryBinder::named_table(const sql::Name& name, const sql::TableReference& reference, const Scope& around) {
    QUARRY_CHECK(count_part(name.where));
    for (const CommonTables* tables = around.tables; tables != nullptr; tables = tables->before) {
        const sql::CommonTable& common = *tables->table;
        if (!same_name(common.name.text, name.text))
            continue;
        // It is bound again for each use, so every use has its own columns.
        tables->used = true;
        QUARRY_TRY(plan, query(*common.query, tables->outer, tables->before, false));
        return name_columns(std::move(plan), reference.alias ? reference.alias->text : common.name.text,
                            common.columns, reference);
    }
    QUARRY_TRY_CONST(table, find_table(name, catalogue_));
    Scan scan{table, reference.alias ? reference.alias->text : table->name, {}, reference.where};
    std::vector<PlanColumn> columns;
    for (std::size_t index = 0; index < table->columns.size(); ++index) {
        scan.columns.push_back(index);
        columns.push_back({ids_.take(), table->columns[index].name, table->columns[index].type});
    }
    const std::string alias = scan.alias;
    return name_columns(make_plan(std::move(scan), nullptr, std::move(columns)), alias, {}, reference);
}

Result<QueryBinder::Tables> QueryBinder::join(const sql::Join& node, SourceRange where, const Scope& around) {
    const Level level(*this, 1);
    QUARRY_CHECK(check_level(where));
    QUARRY_TRY(left, table(*node.left, around));
    QUARRY_TRY(right, table(*node.right, around));
    return node.using_list.empty() ? join_on(node, std::move(left), std::move(right), around)
                                   : join_using(node, std::move(left), std::move(right), around);
}

Result<QueryBinder::Tables> QueryBinder::join_on(const sql::Join& node, Tables left, Tables right,
                                                 const Scope& around) {
    std::set<std::string> names;
    for (const Scope::Entry& entry : left.columns)
        names.insert(lower_case(entry.table));
    for (const Scope::Entry& entry : right.columns) {
        if (!entry.table.empty() && names.contains(lower_case(entry.table))) {
            return fail(ErrorCode::binding, std::format("there are two tables {} in FROM", entry.table),
                        "give one of them another name with AS",
                        node.right ? std::optional(node.right->where) : std::nullopt);
        }
    }
    Scope scope{std::move(left.columns), around.outer, around.tables};
    scope.columns.insert(scope.columns.end(), right.columns.begin(), right.columns.end());
    Join join;
    join.kind = node.kind == sql::JoinKind::full                                        ? JoinKind::full
                : node.kind == sql::JoinKind::left || node.kind == sql::JoinKind::right ? JoinKind::left
                                                                                        : JoinKind::inner;
    std::vector<Condition> conditions;
    if (node.condition) {
        std::vector<Subquery> none;
        QUARRY_ASSIGN(conditions,
                      bind_conditions(*node.condition, ExpressionBinder{*this, scope, "ON", none}));
    }
    std::vector<Condition> later;
    for (Condition& condition : conditions) {
        // An inner join is the same as a filter behind it.
        if (join.kind == JoinKind::inner && (!later.empty() || !condition.subqueries.empty())) {
            later.push_back(std::move(condition));
            continue;
        }
        for (Subquery& subquery : condition.subqueries) {
            bool uses_left = false;
            bool uses_right = false;
            const auto look = [&](const Expression& expression) {
                for_each_column(expression, [&](const Expression& column) {
                    uses_left = uses_left || has_column(left.plan->columns, column.index);
                    uses_right = uses_right || has_column(right.plan->columns, column.index);
                });
            };
            std::ranges::for_each(subquery.join.conditions, look);
            if (subquery.join.member)
                look(*subquery.join.member);
            if (uses_left && uses_right) {
                return fail(
                    ErrorCode::unsupported,
                    "a subquery in ON of an outer join that uses columns of both sides is not supported", {},
                    condition.value.where);
            }
            PlanPtr& side = uses_right ? right.plan : left.plan;
            side = make_join(std::move(subquery.join), std::move(side), std::move(subquery.plan),
                             std::move(subquery.mark));
        }
        join.conditions.push_back(std::move(condition.value));
    }
    // RIGHT JOIN: the side that keeps all of its rows is the left one.
    if (node.kind == sql::JoinKind::right)
        std::swap(left.plan, right.plan);
    PlanPtr plan = make_join(std::move(join), std::move(left.plan), std::move(right.plan));
    return Tables{add_conditions(std::move(plan), std::move(later)), std::move(scope.columns)};
}

Result<QueryBinder::Tables> QueryBinder::join_using(const sql::Join& node, Tables left, Tables right,
                                                    const Scope& around) {
    std::vector<Expression> conditions;
    Project merged; // the columns of a FULL JOIN that have a value if one of the sides has one
    std::vector<PlanColumn> added;
    for (const sql::Name& name : node.using_list) {
        std::vector<Expression> sides;
        for (Tables* const side : {&left, &right}) {
            const Scope scope{side->columns, nullptr, nullptr};
            const sql::ColumnName column{std::nullopt, name};
            QUARRY_TRY(found, scope.find(column, name.where));
            if (!found)
                return scope.missing(column, name.where);
            sides.push_back(std::move(*found));
        }
        const std::size_t left_id = sides[0].index;
        const std::size_t right_id = sides[1].index;
        const auto entry_of = [&](Tables& side, std::size_t id) {
            return std::ranges::find_if(side.columns, [&](const Scope::Entry& entry) {
                return entry.id == id && !entry.only_qualified && same_name(entry.name, name.text);
            });
        };
        const auto left_entry = entry_of(left, left_id);
        const auto right_entry = entry_of(right, right_id);
        Scope::Entry one = *left_entry;
        if (node.kind == sql::JoinKind::right) {
            one.id = right_id;
            one.type = right_entry->type;
        }
        std::vector<Expression> compared = sides;
        QUARRY_CHECK(unify_to_compare(compared));
        QUARRY_TRY_CONST(type, unify(sides, "cannot be compared"));
        if (node.kind == sql::JoinKind::full) {
            one.id = ids_.take();
            one.type = type;
            added.push_back({one.id, one.name, type});
            merged.expressions.push_back(make(Operation::coalesce, type, name.where, std::move(sides)));
        }
        conditions.push_back(make(Operation::equal, boolean, name.where, std::move(compared)));
        right_entry->only_qualified = true;
        if (one.id != left_id) {
            one.table.clear();
            left_entry->only_qualified = true;
            left.columns.insert(left_entry, std::move(one));
        }
    }
    const sql::Join plain{node.kind, nullptr, nullptr, nullptr, {}};
    QUARRY_TRY(result, join_on(plain, std::move(left), std::move(right), around));
    std::get<Join>(result.plan->node).conditions = std::move(conditions);
    if (added.empty())
        return result;
    for (std::size_t index = result.plan->columns.size(); index > 0; --index)
        merged.expressions.insert(merged.expressions.begin(), make_column(result.plan->columns[index - 1]));
    std::vector<PlanColumn> columns = result.plan->columns;
    columns.insert(columns.end(), added.begin(), added.end());
    result.plan = make_plan(std::move(merged), std::move(result.plan), std::move(columns));
    return result;
}

Result<std::vector<Expression>> QueryBinder::group_by(const sql::Select& select, ExpressionBinder& binder) {
    std::vector<Expression> groups;
    for (const auto& expression : select.group_by) {
        QUARRY_TRY(place, position(*expression, select.items.size(), "GROUP BY"));
        const sql::Expression& source = place ? *select.items[*place].expression : *expression;
        QUARRY_TRY(group, binder.bind(source));
        if (group.type.is(TypeId::null))
            QUARRY_ASSIGN(group, cast(std::move(group), integer));
        groups.push_back(std::move(group));
    }
    return groups;
}

Result<void> QueryBinder::bind_items(const sql::Select& select, ExpressionBinder& binder, bool keep_null,
                                     std::vector<Item>& items) const {
    for (const sql::SelectItem& item : select.items) {
        if (const auto* star = std::get_if<sql::Star>(&item.expression->node)) {
            QUARRY_CHECK(expand(*star, binder.scope, item.expression->where, items));
            continue;
        }
        QUARRY_TRY(value, binder.bind(*item.expression));
        if (value.type.is(TypeId::null) && !keep_null)
            QUARRY_ASSIGN(value, cast(std::move(value), integer));
        std::string name = item.alias ? item.alias->text : title(*item.expression);
        if (!item.alias && value.operation == Operation::column) {
            const auto entry = std::ranges::find(binder.scope.columns, value.index, &Scope::Entry::id);
            if (entry != binder.scope.columns.end())
                name = entry->name;
        }
        items.push_back({std::move(value), std::move(name)});
    }
    return check_length(items.size(), "SELECT", select.range);
}

Result<PlanPtr> QueryBinder::select(const sql::Select& select, const std::vector<sql::OrderItem>& order_by,
                                    const Scope* outer, const CommonTables* tables, bool keep_null) {
    QUARRY_CHECK(check_length(select.items.size(), "SELECT", select.range));
    QUARRY_CHECK(check_length(select.group_by.size(), "GROUP BY", select.range));
    const std::size_t first = ids_.next();
    Scope scope{{}, outer, tables};
    QUARRY_TRY(source, from(select, scope));
    scope.columns = std::move(source.columns);
    PlanPtr plan = std::move(source.plan);
    if (select.where) {
        std::vector<Subquery> none;
        QUARRY_TRY(conditions, bind_conditions(*select.where, ExpressionBinder{*this, scope, "WHERE", none}));
        plan = add_conditions(std::move(plan), std::move(conditions));
    }

    // Subqueries belong below or above the aggregation.
    std::vector<Subquery> below;
    std::vector<Subquery> above;
    KnownSubqueries known;
    std::vector<AggregateCall> aggregates;
    ExpressionBinder group_binder{*this, scope, "GROUP BY", below, nullptr, nullptr, &select.items, &known};
    QUARRY_TRY(groups, group_by(select, group_binder));
    std::vector<Condition> having;
    if (select.having) {
        QUARRY_ASSIGN(having, bind_conditions(*select.having,
                                              ExpressionBinder{*this, scope, "HAVING", above, &aggregates,
                                                               &below, &select.items, &known}));
    }
    std::vector<Item> items;
    ExpressionBinder binder{*this, scope, "SELECT", above, &aggregates, &below, nullptr, &known};
    QUARRY_CHECK(bind_items(select, binder, keep_null, items));
    const std::size_t visible = items.size();
    binder.clause = "ORDER BY";
    binder.aliases = &select.items;
    QUARRY_TRY_CONST(keys, order_keys(select, order_by, binder, items));
    QUARRY_CHECK(check_length(aggregates.size(), "the list of aggregate functions", select.range));

    plan = add_subqueries(std::move(plan), std::move(below));
    if (!groups.empty() || !aggregates.empty() || !having.empty()) {
        std::vector<PlanColumn> results;
        for (const Expression& group : groups) {
            const bool plain = group.operation == Operation::column;
            const auto entry = std::ranges::find(scope.columns, group.index, &Scope::Entry::id);
            results.push_back({plain ? group.index : ids_.take(),
                               plain && entry != scope.columns.end() ? entry->name : "", group.type});
        }
        // What is above the aggregation and does not come from its input.
        std::set<std::size_t> kept;
        const auto keep = [&](const std::vector<Subquery>& subqueries) {
            for (const Subquery& subquery : subqueries) {
                for (const PlanColumn& column : subquery.plan->columns)
                    kept.insert(column.id);
                if (subquery.mark)
                    kept.insert(subquery.mark->id);
            }
        };
        keep(above);
        for (const Condition& condition : having)
            keep(condition.subqueries);
        for (const AggregateCall& call : aggregates)
            kept.insert(call.id);
        Lifter lifter(groups, results, std::move(kept), first, scope);
        for (Item& item : items)
            QUARRY_CHECK(lifter.lift(item.value));
        for (Condition& condition : having) {
            QUARRY_CHECK(lifter.lift(condition.value));
            QUARRY_CHECK(lifter.lift(condition.subqueries));
        }
        QUARRY_CHECK(lifter.lift(above));
        std::vector<PlanColumn> columns = results;
        for (const AggregateCall& call : aggregates)
            columns.push_back({call.id, "", call.type});
        plan = make_plan(Aggregate{std::move(groups), std::move(aggregates)}, std::move(plan),
                         std::move(columns));
        plan = add_conditions(std::move(plan), std::move(having));
    }
    plan = add_subqueries(std::move(plan), std::move(above));
    plan = project(std::move(plan), std::move(items));
    if (select.distinct) {
        Aggregate distinct;
        for (const PlanColumn& column : plan->columns)
            distinct.groups.push_back(make_column(column, select.range));
        auto columns = plan->columns;
        plan = make_plan(std::move(distinct), std::move(plan), std::move(columns));
    }
    return keep_first(sort(std::move(plan), keys), visible);
}

/// Finds the places in the SELECT list to sort by. What is not there is added to `items`.
Result<std::vector<QueryBinder::OrderKey>>
QueryBinder::order_keys(const sql::Select& select, const std::vector<sql::OrderItem>& order_by,
                        ExpressionBinder& binder, std::vector<Item>& items) const {
    const std::size_t visible = items.size();
    std::vector<OrderKey> keys;
    if (order_by.empty())
        return keys;
    std::multimap<std::uint64_t, std::size_t> known;
    for (std::size_t index = 0; index < items.size(); ++index)
        known.emplace(items[index].value.hash(), index);
    for (const sql::OrderItem& item : order_by) {
        QUARRY_TRY(place, position(*item.expression, visible, "ORDER BY"));
        const auto* name = std::get_if<sql::ColumnName>(&item.expression->node);
        for (std::size_t index = 0; !place && name != nullptr && !name->table && index < visible; ++index) {
            // A name of the SELECT list goes before a column of the table.
            if (same_name(items[index].name, name->column.text))
                place = index;
        }
        if (place) {
            keys.push_back({*place, &item});
            continue;
        }
        QUARRY_TRY(value, binder.bind(*item.expression));
        const std::uint64_t hash = value.hash();
        const auto found = find_same(
            known, hash, value, [&](std::size_t index) -> const Expression& { return items[index].value; });
        keys.push_back({found.value_or(items.size()), &item});
        if (found)
            continue;
        if (select.distinct) {
            return fail(ErrorCode::binding,
                        "with SELECT DISTINCT, ORDER BY can only use what is in the SELECT list", {},
                        item.expression->where);
        }
        if (value.type.is(TypeId::null)) {
            QUARRY_ASSIGN(value, cast(std::move(value), Type{TypeId::integer}));
        }
        items.push_back({std::move(value), ""});
        known.emplace(items.back().value.hash(), items.size() - 1);
    }
    return keys;
}

Result<storage::TablePtr> find_table(const sql::Name& name, const storage::Catalogue& catalogue) {
    if (auto table = catalogue.find(name.text))
        return table;
    const auto tables = catalogue.tables();
    std::vector<std::string_view> names;
    names.reserve(tables.size());
    for (const auto& table : tables)
        names.push_back(table->name);
    const std::string_view close = closest_name(name.text, names);
    if (close.empty()) {
        return fail(ErrorCode::binding, std::format("there is no table {}", name.text),
                    names.empty() ? "load a CSV file or use CREATE TABLE first" : "", name.where);
    }
    return unknown_name(std::format("there is no table {}", name.text), close, name.where);
}

Result<PlanPtr> bind_query(const sql::Query& query, std::string_view text,
                           const storage::Catalogue& catalogue) {
    QUARRY_TRY(plan, QueryBinder(text, catalogue).query(query, nullptr, nullptr, false));
    QUARRY_CHECK(check_depth(*plan));
    return plan;
}

Result<std::vector<ColumnInfo>> bind_columns(const std::vector<sql::ColumnDefinition>& columns) {
    std::vector<ColumnInfo> result;
    QUARRY_CHECK(check_length(columns.size(), "the list of columns", {}));
    for (const sql::ColumnDefinition& column : columns) {
        auto type = Type::from_name(column.type.name, column.type.parameters);
        if (!type) {
            type.error().where = column.type.where;
            return std::unexpected(std::move(type.error()));
        }
        for (const ColumnInfo& other : result) {
            if (same_name(other.name, column.name.text)) {
                return fail(ErrorCode::binding, std::format("there are two columns {}", column.name.text), {},
                            column.name.where);
            }
        }
        result.push_back({column.name.text, *type});
    }
    return result;
}

} // namespace quarry::bind

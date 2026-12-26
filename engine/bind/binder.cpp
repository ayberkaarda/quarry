#include "engine/bind/binder.hpp"

#include "engine/bind/scope.hpp"
#include "engine/common/text.hpp"

#include <algorithm>
#include <format>
#include <map>
#include <optional>
#include <utility>

namespace quarry::bind {

namespace {

PlanPtr make_plan(decltype(Plan::node) node, PlanPtr input, std::vector<ColumnInfo> columns) {
    auto plan = std::make_unique<Plan>();
    plan->node = std::move(node);
    if (input)
        plan->inputs.push_back(std::move(input));
    plan->columns = std::move(columns);
    return plan;
}

PlanPtr add_filter(PlanPtr input, Expression condition) {
    auto columns = input->columns;
    return make_plan(Filter{std::move(condition)}, std::move(input), std::move(columns));
}

/// The first `count` columns, unchanged.
PlanPtr keep_first(PlanPtr input, std::size_t count) {
    if (input->columns.size() == count)
        return input;
    Project project;
    std::vector<ColumnInfo> columns(input->columns.begin(),
                                    input->columns.begin() + static_cast<std::ptrdiff_t>(count));
    for (std::size_t index = 0; index < count; ++index) {
        project.expressions.push_back(make_column(index, columns[index].type, {}));
    }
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

/// Finds an expression in a list without comparing it with all of them, which
/// takes too long for thousands of long expressions.
class ExpressionIndex {
  public:
    explicit ExpressionIndex(const std::vector<Expression>& list) : list_(list) {
        for (std::size_t index = 0; index < list.size(); ++index)
            places_.emplace(list[index].hash(), index);
    }

    /// The first place in the list.
    [[nodiscard]] std::optional<std::size_t> find(const Expression& expression, std::uint64_t hash) const {
        const auto [begin, end] = places_.equal_range(hash);
        const auto found = std::find_if(
            begin, end, [&](const auto& place) { return expression.same(list_[place.second]); });
        return found == end ? std::nullopt : std::optional(found->second);
    }
    /// Has to be called after an expression was added to the list.
    void add_last(std::uint64_t hash) { places_.emplace(hash, list_.size() - 1); }

  private:
    const std::vector<Expression>& list_;
    std::multimap<std::uint64_t, std::size_t> places_;
};

/// Turns expressions over the input of an aggregation into ones over its result.
class Lifter {
  public:
    Lifter(const std::vector<Expression>& groups, const Scope& scope)
        : groups_(groups), index_(groups), scope_(scope) {}

    Result<Expression> lift(Expression expression) {
        nodes_.clear();
        measure(expression);
        next_ = 0;
        return replace(std::move(expression));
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

    Result<Expression> replace(Expression expression) {
        const Node node = nodes_[next_++];
        if (const auto group = index_.find(expression, node.hash)) {
            next_ = node.end;
            return make_column(*group, expression.type, expression.where);
        }
        if (expression.operation == Operation::aggregate) {
            return make_column(groups_.size() + expression.index, expression.type, expression.where);
        }
        if (expression.operation == Operation::column) {
            const std::string& name = scope_.columns[expression.index].name;
            return fail(
                ErrorCode::binding, std::format("{} has many values for each group", name),
                std::format("add {} to GROUP BY, or use an aggregate function like min({})", name, name),
                expression.where);
        }
        for (Expression& argument : expression.arguments) {
            QUARRY_ASSIGN(argument, replace(std::move(argument)));
        }
        return expression;
    }

    const std::vector<Expression>& groups_;
    ExpressionIndex index_;
    const Scope& scope_;
    std::vector<Node> nodes_;
    std::size_t next_ = 0;
};

class QueryBinder {
  public:
    QueryBinder(std::string_view text, const storage::Catalogue& catalogue)
        : text_(text), catalogue_(catalogue) {}

    Result<PlanPtr> query(const sql::Query& query) {
        if (!query.with.empty()) {
            return fail(ErrorCode::unsupported, "WITH is not supported yet", {}, query.with[0].name.where);
        }
        QUARRY_CHECK(check_length(query.order_by.size(), "ORDER BY", query.where));
        PlanPtr plan;
        if (query.selects.size() == 1) {
            QUARRY_ASSIGN(plan, select(query.selects[0], query.order_by, false));
        } else {
            QUARRY_ASSIGN(plan, union_all(query));
        }
        QUARRY_TRY_CONST(count, row_count(query.limit, "LIMIT"));
        QUARRY_TRY_CONST(offset, row_count(query.offset, "OFFSET"));
        if (!count && !offset)
            return plan;
        auto columns = plan->columns;
        return make_plan(Limit{count, offset.value_or(0)}, std::move(plan), std::move(columns));
    }

  private:
    struct OrderKey {
        std::size_t column;
        const sql::OrderItem* item;
    };

    static PlanPtr sort(PlanPtr input, const std::vector<OrderKey>& keys) {
        if (keys.empty())
            return input;
        Sort node;
        for (const auto& [column, item] : keys) {
            node.keys.push_back({column, item->descending, item->nulls_first.value_or(false)});
        }
        auto columns = input->columns;
        return make_plan(std::move(node), std::move(input), std::move(columns));
    }

    Result<PlanPtr> union_all(const sql::Query& query) {
        auto result = std::make_unique<Plan>();
        result->node = UnionAll{};
        for (const sql::Select& part : query.selects) {
            QUARRY_TRY(input, select(part, {}, true));
            if (result->inputs.empty()) {
                result->columns = input->columns;
            } else if (input->columns.size() != result->columns.size()) {
                return fail(ErrorCode::binding,
                            std::format("the parts of UNION ALL have {} and {} columns",
                                        result->columns.size(), input->columns.size()),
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
        for (ColumnInfo& column : result->columns) {
            if (column.type.is(TypeId::null))
                column.type = Type{TypeId::integer};
        }
        for (PlanPtr& input : result->inputs) {
            if (input->columns == result->columns)
                continue;
            Project project;
            for (std::size_t index = 0; index < result->columns.size(); ++index) {
                QUARRY_TRY(value, cast(make_column(index, input->columns[index].type, query.where),
                                       result->columns[index].type, query.where));
                project.expressions.push_back(std::move(value));
            }
            input = make_plan(std::move(project), std::move(input), result->columns);
        }

        Scope scope;
        for (const ColumnInfo& column : result->columns)
            scope.columns.push_back({"", column.name, column.type});
        ExpressionBinder binder{scope, "ORDER BY of a UNION ALL"};
        Project project;
        for (std::size_t index = 0; index < scope.columns.size(); ++index) {
            project.expressions.push_back(make_column(index, scope.columns[index].type, query.where));
        }
        std::vector<OrderKey> keys;
        auto columns = result->columns;
        for (const sql::OrderItem& item : query.order_by) {
            QUARRY_TRY(place, position(*item.expression, result->columns.size(), "ORDER BY"));
            if (place) {
                keys.push_back({*place, &item});
                continue;
            }
            QUARRY_TRY(value, binder.bind(*item.expression));
            if (value.operation == Operation::column) {
                keys.push_back({value.index, &item});
                continue;
            }
            keys.push_back({project.expressions.size(), &item});
            columns.push_back({"", value.type});
            project.expressions.push_back(std::move(value));
        }
        const std::size_t visible = result->columns.size();
        if (columns.size() > visible)
            result = make_plan(std::move(project), std::move(result), std::move(columns));
        return keep_first(sort(std::move(result), keys), visible);
    }

    Result<PlanPtr> from(const sql::Select& select, Scope& scope) {
        if (select.from.empty())
            return make_plan(OneRow{}, nullptr, {});
        const auto unsupported = [](std::string_view what, SourceRange where) {
            return fail(ErrorCode::unsupported, std::format("{} not supported yet", what),
                        "a query can read one table", where);
        };
        if (select.from.size() > 1)
            return unsupported("more than one table is", select.from[1]->where);
        const sql::TableReference& reference = *select.from[0];
        if (std::holds_alternative<sql::Join>(reference.node))
            return unsupported("a join is", reference.where);
        if (std::holds_alternative<sql::DerivedTable>(reference.node)) {
            return unsupported("a subquery in FROM is", reference.where);
        }
        QUARRY_TRY(table, find_table(std::get<sql::NamedTable>(reference.node).name, catalogue_));
        if (reference.column_aliases.size() > table->columns.size()) {
            return fail(ErrorCode::binding,
                        std::format("{} has only {} columns", table->name, table->columns.size()), {},
                        reference.where);
        }
        for (std::size_t index = 0; index < table->columns.size(); ++index) {
            const ColumnInfo& column = table->columns[index];
            scope.columns.push_back(
                {reference.alias ? reference.alias->text : table->name,
                 index < reference.column_aliases.size() ? reference.column_aliases[index].text : column.name,
                 column.type});
        }
        auto columns = table->columns;
        return make_plan(Scan{std::move(table)}, nullptr, std::move(columns));
    }

    /// The text of an expression on one line.
    [[nodiscard]] std::string title(const sql::Expression& expression) const {
        if (const auto* column = std::get_if<sql::ColumnName>(&expression.node))
            return column->column.text;
        std::string result;
        const std::string_view text =
            text_.substr(expression.where.begin, expression.where.end - expression.where.begin);
        for (const char character : text) {
            const bool space =
                character == ' ' || character == '\n' || character == '\r' || character == '\t';
            if (!space) {
                result += character;
            } else if (!result.ends_with(' ')) {
                result += ' ';
            }
        }
        return result;
    }

    static Result<void> expand(const sql::Star& star, const Scope& scope, SourceRange where,
                               std::vector<Expression>& items, std::vector<ColumnInfo>& columns) {
        const std::size_t before = items.size();
        for (std::size_t index = 0; index < scope.columns.size(); ++index) {
            const Scope::Entry& entry = scope.columns[index];
            if (star.table && !same_name(star.table->text, entry.table))
                continue;
            items.push_back(make_column(index, entry.type, where));
            columns.push_back({entry.name, entry.type});
        }
        if (items.size() > before)
            return {};
        if (star.table) {
            return fail(ErrorCode::binding,
                        std::format("there is no table {} in this query", star.table->text), {},
                        star.table->where);
        }
        return fail(ErrorCode::binding, "SELECT * needs a FROM", {}, where);
    }

    Result<std::vector<Expression>> group_by(const sql::Select& select, const Scope& scope) {
        std::vector<Expression> groups;
        ExpressionBinder binder{scope, "GROUP BY", nullptr, &select.items};
        for (const auto& expression : select.group_by) {
            QUARRY_TRY(place, position(*expression, select.items.size(), "GROUP BY"));
            const sql::Expression& source = place ? *select.items[*place].expression : *expression;
            QUARRY_TRY(group, binder.bind(source));
            if (group.type.is(TypeId::null))
                QUARRY_ASSIGN(group, cast(std::move(group), Type{TypeId::integer}));
            groups.push_back(std::move(group));
        }
        return groups;
    }

    Result<PlanPtr> select(const sql::Select& select, const std::vector<sql::OrderItem>& order_by,
                           bool keep_null) {
        QUARRY_CHECK(check_length(select.items.size(), "SELECT", select.range));
        QUARRY_CHECK(check_length(select.group_by.size(), "GROUP BY", select.range));
        Scope scope;
        QUARRY_TRY(plan, from(select, scope));
        if (select.where) {
            ExpressionBinder binder{scope, "WHERE"};
            QUARRY_TRY(condition, binder.bind_condition(*select.where));
            plan = add_filter(std::move(plan), std::move(condition));
        }
        QUARRY_TRY(groups, group_by(select, scope));

        std::vector<AggregateCall> aggregates;
        std::vector<Expression> items;
        std::vector<ColumnInfo> columns;
        ExpressionBinder binder{scope, "SELECT", &aggregates};
        for (const sql::SelectItem& item : select.items) {
            if (const auto* star = std::get_if<sql::Star>(&item.expression->node)) {
                QUARRY_CHECK(expand(*star, scope, item.expression->where, items, columns));
                continue;
            }
            QUARRY_TRY(value, binder.bind(*item.expression));
            if (value.type.is(TypeId::null) && !keep_null) {
                QUARRY_ASSIGN(value, cast(std::move(value), Type{TypeId::integer}));
            }
            std::string name = item.alias ? item.alias->text : title(*item.expression);
            if (!item.alias && value.operation == Operation::column)
                name = scope.columns[value.index].name;
            columns.push_back({std::move(name), value.type});
            items.push_back(std::move(value));
        }
        QUARRY_CHECK(check_length(items.size(), "SELECT", select.range));

        std::optional<Expression> having;
        if (select.having) {
            ExpressionBinder having_binder{scope, "HAVING", &aggregates, &select.items};
            QUARRY_ASSIGN(having, having_binder.bind_condition(*select.having));
        }
        const std::size_t visible = items.size();
        QUARRY_TRY_CONST(keys, order_keys(select, order_by, scope, aggregates, items, columns));
        QUARRY_CHECK(check_length(aggregates.size(), "the list of aggregate functions", select.range));

        if (!groups.empty() || !aggregates.empty() || having) {
            Lifter lifter(groups, scope);
            for (Expression& item : items)
                QUARRY_ASSIGN(item, lifter.lift(std::move(item)));
            if (having)
                QUARRY_ASSIGN(*having, lifter.lift(std::move(*having)));
            std::vector<ColumnInfo> results;
            for (const Expression& group : groups)
                results.push_back({"", group.type});
            for (const AggregateCall& call : aggregates)
                results.push_back({"", call.type});
            plan = make_plan(Aggregate{std::move(groups), std::move(aggregates)}, std::move(plan),
                             std::move(results));
            if (having)
                plan = add_filter(std::move(plan), std::move(*having));
        }
        plan = make_plan(Project{std::move(items)}, std::move(plan), std::move(columns));
        if (select.distinct) {
            Aggregate distinct;
            auto all = plan->columns;
            for (std::size_t index = 0; index < all.size(); ++index) {
                distinct.groups.push_back(make_column(index, all[index].type, select.range));
            }
            plan = make_plan(std::move(distinct), std::move(plan), std::move(all));
        }
        return keep_first(sort(std::move(plan), keys), visible);
    }

    /// Finds the columns to sort by. What is not in the SELECT list is added to
    /// `items` and `columns`.
    Result<std::vector<OrderKey>> order_keys(const sql::Select& select,
                                             const std::vector<sql::OrderItem>& order_by, const Scope& scope,
                                             std::vector<AggregateCall>& aggregates,
                                             std::vector<Expression>& items,
                                             std::vector<ColumnInfo>& columns) {
        const std::size_t visible = items.size();
        std::vector<OrderKey> keys;
        if (order_by.empty())
            return keys;
        ExpressionIndex known(items);
        ExpressionBinder binder{scope, "ORDER BY", &aggregates, &select.items};
        for (const sql::OrderItem& item : order_by) {
            QUARRY_TRY(place, position(*item.expression, visible, "ORDER BY"));
            const auto* name = std::get_if<sql::ColumnName>(&item.expression->node);
            for (std::size_t index = 0; !place && name != nullptr && !name->table && index < visible;
                 ++index) {
                // A name of the SELECT list goes before a column of the table.
                if (same_name(columns[index].name, name->column.text))
                    place = index;
            }
            if (place) {
                keys.push_back({*place, &item});
                continue;
            }
            QUARRY_TRY(value, binder.bind(*item.expression));
            const std::uint64_t hash = value.hash();
            const auto found = known.find(value, hash);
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
            columns.push_back({"", value.type});
            items.push_back(std::move(value));
            known.add_last(items.back().hash());
        }
        return keys;
    }

    std::string_view text_;
    const storage::Catalogue& catalogue_;
};

} // namespace

Result<storage::TablePtr> find_table(const sql::Name& name, const storage::Catalogue& catalogue) {
    if (auto table = catalogue.find(name.text))
        return table;
    const auto tables = catalogue.tables();
    std::vector<std::string_view> names;
    names.reserve(tables.size());
    for (const auto& table : tables)
        names.push_back(table->name);
    const std::string_view close = closest_name(name.text, names);
    return fail(ErrorCode::binding, std::format("there is no table {}", name.text),
                names.empty()   ? "load a CSV file or use CREATE TABLE first"
                : close.empty() ? ""
                                : std::format("did you mean {}?", close),
                name.where);
}

Result<PlanPtr> bind_query(const sql::Query& query, std::string_view text,
                           const storage::Catalogue& catalogue) {
    return QueryBinder(text, catalogue).query(query);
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

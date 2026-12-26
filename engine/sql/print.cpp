#include "engine/sql/print.hpp"

#include <array>
#include <format>
#include <utility>

namespace quarry::sql {

namespace {

template <class... Functions>
struct Overloaded : Functions... {
    using Functions::operator()...;
};

std::string quoted(std::string_view text, char quote) {
    std::string result(1, quote);
    for (const char c : text) {
        if (c == quote)
            result.push_back(quote);
        result.push_back(c);
    }
    result.push_back(quote);
    return result;
}

/// Names always get quotes, so no list of keywords is needed here.
std::string print(const Name& name) { return quoted(name.text, '"'); }

template <class Items, class Print>
std::string list(const Items& items, Print print_one) {
    std::string result;
    for (const auto& item : items) {
        if (!result.empty())
            result += ", ";
        result += print_one(item);
    }
    return result;
}

constexpr auto print_name = [](const Name& name) { return print(name); };
constexpr auto print_pointer = [](const ExpressionPtr& expression) { return print(*expression); };

std::string print(const TypeName& type) {
    std::string result = quoted(type.name, '"');
    if (!type.parameters.empty()) {
        result +=
            "(" + list(type.parameters, [](std::uint32_t value) { return std::to_string(value); }) + ")";
    }
    return result;
}

std::string_view negation(bool negated) { return negated ? "NOT " : ""; }

std::string print(const Case& node) {
    std::string result = "CASE";
    if (node.operand)
        result += " " + print(*node.operand);
    for (const auto& [condition, value] : node.branches) {
        result += std::format(" WHEN {} THEN {}", print(*condition), print(*value));
    }
    if (node.otherwise)
        result += " ELSE " + print(*node.otherwise);
    return result + " END";
}

std::string print(const TableReference& table) {
    std::string result =
        std::visit(Overloaded{
                       [](const NamedTable& node) { return print(node.name); },
                       [](const DerivedTable& node) { return "(" + print(*node.query) + ")"; },
                       [](const Join& node) {
                           static constexpr std::array<std::string_view, 5> kinds{"INNER", "LEFT", "RIGHT",
                                                                                  "FULL", "CROSS"};
                           std::string text =
                               std::format("({} {} JOIN {}", print(*node.left),
                                           kinds.at(static_cast<std::size_t>(node.kind)), print(*node.right));
                           if (node.condition)
                               text += " ON " + print(*node.condition);
                           if (!node.using_list.empty())
                               text += " USING (" + list(node.using_list, print_name) + ")";
                           return text + ")";
                       },
                   },
                   table.node);
    if (table.alias)
        result += " AS " + print(*table.alias);
    if (!table.column_aliases.empty())
        result += " (" + list(table.column_aliases, print_name) + ")";
    return result;
}

std::string print(const Select& select) {
    std::string result = select.distinct ? "SELECT DISTINCT " : "SELECT ";
    result += list(select.items, [](const SelectItem& item) {
        return print(*item.expression) + (item.alias ? " AS " + print(*item.alias) : "");
    });
    if (!select.from.empty()) {
        result += " FROM " + list(select.from, [](const TableReferencePtr& table) { return print(*table); });
    }
    if (select.where)
        result += " WHERE " + print(*select.where);
    if (!select.group_by.empty())
        result += " GROUP BY " + list(select.group_by, print_pointer);
    if (select.having)
        result += " HAVING " + print(*select.having);
    return result;
}

std::string print(const OrderItem& item) {
    std::string result = print(*item.expression);
    if (item.descending)
        result += " DESC";
    if (item.nulls_first)
        result += *item.nulls_first ? " NULLS FIRST" : " NULLS LAST";
    return result;
}

} // namespace

std::string_view symbol(BinaryOperator op) {
    static constexpr std::array<std::string_view, 14> symbols{"OR", "AND", "=", "<>", "<", "<=", ">",
                                                              ">=", "+",   "-", "||", "*", "/",  "%"};
    return symbols.at(static_cast<std::size_t>(op));
}

std::string_view name(DateField field) {
    static constexpr std::array<std::string_view, 6> names{"YEAR", "MONTH",  "DAY",
                                                           "HOUR", "MINUTE", "SECOND"};
    return names.at(static_cast<std::size_t>(field));
}

std::string print(const Expression& expression) {
    return std::visit(
        Overloaded{
            [](const Literal& node) {
                switch (node.kind) {
                case LiteralKind::null:
                    return std::string("NULL");
                case LiteralKind::string:
                    return quoted(node.text, '\'');
                // The minus belongs to the number and not to a subtraction before it.
                default:
                    return node.text.starts_with('-') ? "(" + node.text + ")" : node.text;
                }
            },
            [](const Interval& node) { return std::format("INTERVAL '{}' {}", node.count, name(node.unit)); },
            [](const ColumnName& node) {
                return (node.table ? print(*node.table) + "." : "") + print(node.column);
            },
            [](const Star& node) { return node.table ? print(*node.table) + ".*" : std::string("*"); },
            [](const Unary& node) {
                return std::format("({}{})", node.op == UnaryOperator::negate ? "- " : "NOT ",
                                   print(*node.operand));
            },
            [](const Binary& node) {
                return std::format("({} {} {})", print(*node.left), symbol(node.op), print(*node.right));
            },
            [](const IsNull& node) {
                return std::format("({} IS {}NULL)", print(*node.operand), negation(node.negated));
            },
            [](const Between& node) {
                return std::format("({} {}BETWEEN {} AND {})", print(*node.operand), negation(node.negated),
                                   print(*node.low), print(*node.high));
            },
            [](const InList& node) {
                return std::format("({} {}IN ({}))", print(*node.operand), negation(node.negated),
                                   list(node.items, print_pointer));
            },
            [](const InQuery& node) {
                return std::format("({} {}IN ({}))", print(*node.operand), negation(node.negated),
                                   print(*node.query));
            },
            [](const Exists& node) { return "EXISTS (" + print(*node.query) + ")"; },
            [](const ScalarQuery& node) { return "(" + print(*node.query) + ")"; },
            [](const Like& node) {
                return std::format("({} {}LIKE {})", print(*node.operand), negation(node.negated),
                                   print(*node.pattern));
            },
            [](const Case& node) { return print(node); },
            [](const Cast& node) {
                return std::format("CAST({} AS {})", print(*node.operand), print(node.type));
            },
            [](const Extract& node) {
                return std::format("EXTRACT({} FROM {})", name(node.field), print(*node.operand));
            },
            [](const Call& node) {
                // A quoted name is never a function.
                return std::format("{}({}{})", node.function.text, node.distinct ? "DISTINCT " : "",
                                   node.star ? "*" : list(node.arguments, print_pointer));
            },
        },
        expression.node);
}

std::string print(const Query& query) {
    std::string result;
    if (!query.with.empty()) {
        result +=
            "WITH " + list(query.with, [](const CommonTable& table) {
                return std::format("{}{} AS ({})", print(table.name),
                                   table.columns.empty() ? "" : " (" + list(table.columns, print_name) + ")",
                                   print(*table.query));
            });
        result += ' ';
    }
    bool first = true;
    for (const Select& select : query.selects) {
        if (!std::exchange(first, false))
            result += " UNION ALL ";
        result += print(select);
    }
    if (!query.order_by.empty()) {
        result += " ORDER BY " + list(query.order_by, [](const OrderItem& item) { return print(item); });
    }
    if (query.limit)
        result += " LIMIT " + print(*query.limit);
    if (query.offset)
        result += " OFFSET " + print(*query.offset);
    return result;
}

std::string print(const Statement& statement) {
    return std::visit(
        Overloaded{
            [](const QueryPtr& query) { return print(*query); },
            [](const CreateTable& node) {
                if (node.query)
                    return std::format("CREATE TABLE {} AS {}", print(node.name), print(*node.query));
                return std::format("CREATE TABLE {} ({})", print(node.name),
                                   list(node.columns, [](const ColumnDefinition& column) {
                                       return print(column.name) + " " + print(column.type);
                                   }));
            },
            [](const DropTable& node) {
                return std::format("DROP TABLE {}{}", node.if_exists ? "IF EXISTS " : "", print(node.name));
            },
            [](const CopyFrom& node) {
                return std::format("COPY {} FROM {} (FORMAT CSV, HEADER {}, DELIMITER {})", print(node.table),
                                   quoted(node.path, '\''), node.header ? "TRUE" : "FALSE",
                                   quoted(std::string_view(&node.delimiter, 1), '\''));
            },
            [](const Explain& node) {
                std::string_view options = node.analyze ? "ANALYZE " : "";
                if (node.output == Explain::Output::orders)
                    options = "(ORDERS) ";
                if (node.output == Explain::Output::json)
                    options = node.analyze ? "(ANALYZE, FORMAT JSON) " : "(FORMAT JSON) ";
                return std::format("EXPLAIN {}{}", options, print(*node.query));
            },
        },
        statement.node);
}

} // namespace quarry::sql

#include "engine/sql/syntax.hpp"

#include "engine/sql/print.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <utility>

namespace quarry::sql {

namespace {

template <class... Functions>
struct Overloaded : Functions... {
    using Functions::operator()...;
};

/// Longer texts are cut.
constexpr std::size_t most_text = 60;

SourceRange around(SourceRange one, SourceRange other) {
    if (one == SourceRange())
        return other;
    if (other == SourceRange())
        return one;
    return {std::min(one.begin, other.begin), std::max(one.end, other.end)};
}

std::string shorten(std::string text) {
    if (text.size() <= most_text)
        return text;
    std::size_t end = most_text;
    // Not in the middle of a character.
    while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0U) == 0x80U)
        --end;
    text.resize(end);
    return text + "...";
}

std::string upper(std::string_view text) {
    std::string result(text);
    for (char& c : result)
        c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
    return result;
}

std::string full_name(const std::optional<Name>& table, std::string_view name) {
    return table ? std::format("{}.{}", table->text, name) : std::string(name);
}

std::string text_of(const TypeName& type) {
    std::string text = upper(type.name);
    for (std::size_t index = 0; index < type.parameters.size(); ++index)
        text += std::format("{}{}", index == 0 ? "(" : ",", type.parameters[index]);
    return type.parameters.empty() ? text : text + ")";
}

/// Adds the nodes from the top to the bottom. The place of a node without one of its own is the
/// place of all its parts.
class Writer {
  public:
    std::vector<SyntaxNode> take() { return std::move(nodes_); }

    // NOLINTBEGIN(misc-no-recursion): the parser limits the depth
    void add(const Query& query) {
        node("query", query.selects.size() > 1 ? "UNION ALL" : "", query.where, [&] {
            for (const CommonTable& table : query.with)
                node("with", table.name.text, table.name.where, [&] { add(*table.query); });
            for (const Select& select : query.selects)
                add(select);
            for (const OrderItem& item : query.order_by) {
                std::string text = item.descending ? "DESC" : "";
                if (item.nulls_first)
                    text += std::format("{}NULLS {}", text.empty() ? "" : " ",
                                        *item.nulls_first ? "FIRST" : "LAST");
                node("order by", std::move(text), {}, [&] { add(*item.expression); });
            }
            if (query.limit)
                node("limit", "", {}, [&] { add(*query.limit); });
            if (query.offset)
                node("offset", "", {}, [&] { add(*query.offset); });
        });
    }

  private:
    template <class Parts>
    void node(std::string_view kind, std::string text, SourceRange where, Parts parts) {
        const std::size_t place = nodes_.size();
        nodes_.push_back({kind, shorten(std::move(text)), depth_, where});
        ++depth_;
        parts();
        --depth_;
        if (where != SourceRange())
            return;
        for (std::size_t part = place + 1; part < nodes_.size(); ++part) {
            if (nodes_[part].depth == depth_ + 1)
                where = around(where, nodes_[part].where);
        }
        nodes_[place].where = where;
    }
    void leaf(std::string_view kind, std::string text, SourceRange where) {
        node(kind, std::move(text), where, [] {});
    }

    void add(const Select& select) {
        node("select", select.distinct ? "DISTINCT" : "", select.range, [&] {
            for (const SelectItem& item : select.items) {
                if (item.alias) {
                    node("result", item.alias->text, around(item.expression->where, item.alias->where),
                         [&] { add(*item.expression); });
                } else {
                    node("result", "", {}, [&] { add(*item.expression); });
                }
            }
            if (!select.from.empty()) {
                node("from", "", {}, [&] {
                    for (const TableReferencePtr& table : select.from)
                        add(*table);
                });
            }
            if (select.where)
                node("where", "", {}, [&] { add(*select.where); });
            if (!select.group_by.empty()) {
                node("group by", "", {}, [&] {
                    for (const ExpressionPtr& group : select.group_by)
                        add(*group);
                });
            }
            if (select.having)
                node("having", "", {}, [&] { add(*select.having); });
        });
    }

    void add(const TableReference& table) {
        const std::string alias = table.alias ? " AS " + table.alias->text : "";
        std::visit(Overloaded{
                       [&](const NamedTable& named) { leaf("table", named.name.text + alias, table.where); },
                       [&](const DerivedTable& derived) {
                           node("subquery", table.alias ? table.alias->text : "", table.where,
                                [&] { add(*derived.query); });
                       },
                       [&](const Join& join) {
                           static constexpr std::array<std::string_view, 5> kinds{"INNER", "LEFT", "RIGHT",
                                                                                  "FULL", "CROSS"};
                           node("join", std::string(kinds.at(static_cast<std::size_t>(join.kind))),
                                table.where, [&] {
                                    add(*join.left);
                                    add(*join.right);
                                    if (join.condition)
                                        node("on", "", {}, [&] { add(*join.condition); });
                                    for (const Name& name : join.using_list)
                                        leaf("using", name.text, name.where);
                                });
                       },
                   },
                   table.node);
    }

    void add(const Expression& expression) {
        const SourceRange where = expression.where;
        const auto operation = [&](std::string_view text, auto parts) {
            node("operator", std::string(text), where, parts);
        };
        const auto negated = [](bool is, std::string_view text) {
            return (is ? "NOT " : "") + std::string(text);
        };
        std::visit(
            Overloaded{
                [&](const Literal& literal) {
                    static constexpr std::array<std::string_view, 6> kinds{"null",   "boolean", "number",
                                                                           "number", "number",  "text"};
                    leaf(kinds.at(static_cast<std::size_t>(literal.kind)),
                         literal.kind == LiteralKind::null ? "NULL" : literal.text, where);
                },
                [&](const Interval& interval) {
                    leaf("interval", std::format("{} {}", interval.count, name(interval.unit)), where);
                },
                [&](const ColumnName& column) {
                    leaf("column", full_name(column.table, column.column.text), where);
                },
                [&](const Star& star) { leaf("all columns", full_name(star.table, "*"), where); },
                [&](const Unary& unary) {
                    operation(unary.op == UnaryOperator::negate ? "-" : "NOT", [&] { add(*unary.operand); });
                },
                [&](const Binary& binary) {
                    operation(symbol(binary.op), [&] {
                        add(*binary.left);
                        add(*binary.right);
                    });
                },
                [&](const IsNull& test) {
                    operation(test.negated ? "IS NOT NULL" : "IS NULL", [&] { add(*test.operand); });
                },
                [&](const Between& between) {
                    operation(negated(between.negated, "BETWEEN"), [&] {
                        add(*between.operand);
                        add(*between.low);
                        add(*between.high);
                    });
                },
                [&](const InList& in) {
                    operation(negated(in.negated, "IN"), [&] {
                        add(*in.operand);
                        for (const ExpressionPtr& item : in.items)
                            add(*item);
                    });
                },
                [&](const InQuery& in) {
                    operation(negated(in.negated, "IN"), [&] {
                        add(*in.operand);
                        add(*in.query);
                    });
                },
                [&](const Exists& exists) { operation("EXISTS", [&] { add(*exists.query); }); },
                [&](const ScalarQuery& scalar) { node("subquery", "", where, [&] { add(*scalar.query); }); },
                [&](const Like& like) {
                    operation(negated(like.negated, "LIKE"), [&] {
                        add(*like.operand);
                        add(*like.pattern);
                    });
                },
                [&](const Case& choice) {
                    node("case", "", where, [&] {
                        if (choice.operand)
                            add(*choice.operand);
                        for (const Case::Branch& branch : choice.branches) {
                            node("when", "", {}, [&] {
                                add(*branch.condition);
                                add(*branch.result);
                            });
                        }
                        if (choice.otherwise)
                            node("else", "", {}, [&] { add(*choice.otherwise); });
                    });
                },
                [&](const Cast& cast) {
                    node("cast", text_of(cast.type), where, [&] { add(*cast.operand); });
                },
                [&](const Extract& extract) {
                    node("function", std::format("extract {}", name(extract.field)), where,
                         [&] { add(*extract.operand); });
                },
                [&](const Call& call) {
                    node("function",
                         std::format("{}{}", call.function.text,
                                     call.star       ? "(*)"
                                     : call.distinct ? " DISTINCT"
                                                     : ""),
                         where, [&] {
                             for (const ExpressionPtr& argument : call.arguments)
                                 add(*argument);
                         });
                },
            },
            expression.node);
    }
    // NOLINTEND(misc-no-recursion)

    std::vector<SyntaxNode> nodes_;
    std::size_t depth_ = 0;
};

} // namespace

std::vector<SyntaxNode> syntax_of(const Query& query) {
    Writer writer;
    writer.add(query);
    return writer.take();
}

} // namespace quarry::sql

#include "engine/sql/parser.hpp"

#include "engine/common/text.hpp"
#include "engine/sql/token.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <format>
#include <initializer_list>
#include <span>
#include <string>
#include <utility>

namespace quarry::sql {

namespace {

constexpr std::size_t max_tables = 64;

/// Words that cannot be a name without quotes, because they continue a query.
constexpr auto reserved = std::to_array<std::string_view>({
    "all",    "and",      "as",     "asc",       "between", "by",     "case",  "cast",  "create", "cross",
    "desc",   "distinct", "else",   "end",       "except",  "exists", "false", "from",  "full",   "group",
    "having", "in",       "inner",  "intersect", "is",      "join",   "left",  "like",  "limit",  "natural",
    "not",    "null",     "offset", "on",        "or",      "order",  "outer", "right", "select", "then",
    "true",   "union",    "using",  "when",      "where",   "window", "with",
});

struct Unsupported {
    std::string_view word;
    std::string_view hint;
};

/// SQL that is correct but not run here. It must not look like a spelling mistake.
constexpr auto unsupported_statements = std::to_array<Unsupported>({
    {"alter", "load the data into a new table"},
    {"begin", "there are no transactions"},
    {"commit", "there are no transactions"},
    {"delete", "create a new table from the rows that stay"},
    {"grant", "there are no users"},
    {"insert", "use CREATE TABLE ... AS or COPY"},
    {"merge", "use CREATE TABLE ... AS"},
    {"rollback", "there are no transactions"},
    {"set", "there are no settings in SQL"},
    {"truncate", "use DROP TABLE"},
    {"update", "create a new table with the changed values"},
    {"values", "use SELECT ... UNION ALL SELECT ..."},
});

constexpr auto unsupported_clauses = std::to_array<Unsupported>({
    {"except", "use NOT EXISTS"},
    {"fetch", "use LIMIT"},
    {"filter", "use CASE inside of the aggregate"},
    {"for", ""},
    {"intersect", "use EXISTS"},
    {"lateral", "use a correlated subquery"},
    {"natural", "name the columns with USING"},
    {"over", "window functions are not available"},
    {"qualify", ""},
    {"tablesample", ""},
    {"window", "window functions are not available"},
});

std::string upper(std::string_view text) {
    std::string result(text);
    std::ranges::transform(result, result.begin(), [](char c) {
        return c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
    });
    return result;
}

std::string describe(const Token& token) {
    switch (token.kind) {
    case TokenKind::end:
        return "the end of the query";
    case TokenKind::word:
        return upper(token.text);
    case TokenKind::quoted_name:
        return std::format("the name \"{}\"", token.text);
    case TokenKind::string:
        return std::format("the text '{}'", token.text);
    default:
        return token.text;
    }
}

SourceRange join(SourceRange first, SourceRange last) {
    return {std::min(first.begin, last.begin), std::max(first.end, last.end)};
}

class Parser {
  public:
    explicit Parser(std::vector<Token> tokens) : tokens_(std::move(tokens)), closing_(tokens_.size()) {
        std::vector<std::size_t> open;
        for (std::size_t index = 0; index < tokens_.size(); ++index) {
            closing_[index] = tokens_.size() - 1; // if it is never closed
            if (tokens_[index].is_symbol("(")) {
                open.push_back(index);
            } else if (tokens_[index].is_symbol(")") && !open.empty()) {
                closing_[open.back()] = index;
                open.pop_back();
            }
        }
    }

    Result<std::vector<Statement>> statements() {
        std::vector<Statement> all;
        while (true) {
            while (accept_symbol(";")) {
            }
            if (peek().kind == TokenKind::end)
                return all;
            QUARRY_TRY(next, statement());
            all.push_back(std::move(next));
            if (peek().kind != TokenKind::end && !peek().is_symbol(";"))
                return unexpected_token("a semicolon");
        }
    }

    Result<TypeName> only_type() {
        QUARRY_TRY(type, type_name());
        if (peek().kind != TokenKind::end)
            return unexpected_token("the end of the type");
        return type;
    }

  private:
    // ---- tokens

    [[nodiscard]] const Token& peek(std::size_t ahead = 0) const {
        return tokens_[std::min(at_ + ahead, tokens_.size() - 1)];
    }
    const Token& advance() {
        const Token& token = peek();
        if (at_ + 1 < tokens_.size())
            ++at_;
        return token;
    }
    [[nodiscard]] SourceRange last_range() const { return tokens_[at_ == 0 ? 0 : at_ - 1].where; }
    [[nodiscard]] SourceRange since(SourceRange begin) const { return join(begin, last_range()); }

    bool accept_word(std::string_view word) {
        if (!peek().is_word(word))
            return false;
        advance();
        return true;
    }
    bool accept_symbol(std::string_view symbol) {
        if (!peek().is_symbol(symbol))
            return false;
        advance();
        return true;
    }
    [[nodiscard]] bool follows(std::initializer_list<std::string_view> words) const {
        std::size_t ahead = 0;
        return std::ranges::all_of(words, [&](std::string_view word) { return peek(ahead++).is_word(word); });
    }

    [[nodiscard]] std::unexpected<Error> unexpected_token(std::string_view expected) const {
        const Token& token = peek();
        if (token.kind == TokenKind::word) {
            for (const auto& [word, hint] : unsupported_clauses) {
                if (token.text == word)
                    return unsupported(upper(word), hint, token.where);
            }
        }
        return fail(ErrorCode::syntax, std::format("expected {}, found {}", expected, describe(token)), {},
                    token.where);
    }
    [[nodiscard]] static std::unexpected<Error> unsupported(std::string_view what, std::string_view hint,
                                                            SourceRange where) {
        return fail(ErrorCode::unsupported, std::format("{} is not supported", what), std::string(hint),
                    where);
    }

    Result<void> expect_word(std::string_view word) {
        if (accept_word(word))
            return {};
        return unexpected_token(upper(word));
    }
    Result<void> expect_symbol(std::string_view symbol) {
        if (accept_symbol(symbol))
            return {};
        return unexpected_token(symbol);
    }

    [[nodiscard]] static bool is_name(const Token& token) {
        return token.kind == TokenKind::quoted_name ||
               (token.kind == TokenKind::word && !std::ranges::binary_search(reserved, token.text));
    }
    Result<Name> name(std::string_view expected) {
        if (!is_name(peek())) {
            if (peek().kind == TokenKind::word && std::ranges::binary_search(reserved, peek().text)) {
                return fail(
                    ErrorCode::syntax, std::format("expected {}, found {}", expected, describe(peek())),
                    std::format("write \"{}\" with quotes to use it as a name", peek().text), peek().where);
            }
            return unexpected_token(expected);
        }
        const Token& token = advance();
        return Name{token.text, token.where};
    }
    Result<std::vector<Name>> name_list() {
        QUARRY_CHECK(expect_symbol("("));
        std::vector<Name> names;
        do {
            QUARRY_TRY(next, name("a column name"));
            names.push_back(std::move(next));
        } while (accept_symbol(","));
        QUARRY_CHECK(expect_symbol(")"));
        return names;
    }

    /// Counts nested parentheses and subqueries as long as it lives.
    class Nesting {
      public:
        explicit Nesting(std::uint32_t& level) : level_(level) { ++level_; }
        ~Nesting() { --level_; }
        Nesting(const Nesting&) = delete;
        Nesting& operator=(const Nesting&) = delete;

      private:
        std::uint32_t& level_;
    };
    [[nodiscard]] Result<void> check_nesting() const {
        if (nesting_ <= max_nesting)
            return {};
        return fail(ErrorCode::limit, std::format("more than {} levels of nesting", max_nesting), {},
                    peek().where);
    }

    // ---- statements

    Result<Statement> statement() {
        const Token& first = peek();
        if (first.is_word("select") || first.is_word("with") || first.is_symbol("(")) {
            QUARRY_TRY(parsed, query());
            return Statement{std::move(parsed)};
        }
        if (accept_word("create"))
            return create_table();
        if (accept_word("drop"))
            return drop_table();
        if (accept_word("copy"))
            return copy();
        if (accept_word("explain")) {
            QUARRY_TRY(explain, explain_options());
            QUARRY_ASSIGN(explain.query, query());
            return Statement{std::move(explain)};
        }
        if (first.kind == TokenKind::word) {
            for (const auto& [word, hint] : unsupported_statements) {
                if (first.text == word)
                    return unsupported(upper(word), hint, first.where);
            }
        }
        return unexpected_token("SELECT, WITH, CREATE TABLE, DROP TABLE, COPY or EXPLAIN");
    }

    /// EXPLAIN ANALYZE or EXPLAIN (ANALYZE, FORMAT JSON).
    Result<Explain> explain_options() {
        Explain explain{accept_word("analyze"), nullptr};
        const Token& first = peek(1);
        const bool options = !explain.analyze && peek().is_symbol("(") &&
                             (first.is_word("analyze") || first.is_word("format") || first.is_word("orders"));
        if (!options)
            return explain;
        const SourceRange where = first.where;
        static_cast<void>(accept_symbol("("));
        do {
            if (accept_word("analyze")) {
                explain.analyze = true;
            } else if (accept_word("orders")) {
                explain.output = Explain::Output::orders;
            } else if (accept_word("format")) {
                if (accept_word("json")) {
                    explain.output = Explain::Output::json;
                } else if (!accept_word("text")) {
                    return unexpected_token("JSON or TEXT");
                }
            } else {
                return unexpected_token("ANALYZE, FORMAT or ORDERS");
            }
        } while (accept_symbol(","));
        QUARRY_CHECK(expect_symbol(")"));
        if (explain.analyze && explain.output == Explain::Output::orders)
            return fail(ErrorCode::unsupported, "ORDERS cannot be used with ANALYZE", {}, where);
        return explain;
    }

    Result<Statement> create_table() {
        if (!accept_word("table")) {
            if (peek().kind == TokenKind::word) {
                return unsupported("CREATE " + upper(peek().text), "only tables can be created",
                                   peek().where);
            }
            return unexpected_token("TABLE");
        }
        CreateTable create;
        QUARRY_TRY(table, name("a table name"));
        create.name = std::move(table);
        if (accept_word("as")) {
            QUARRY_TRY(parsed, query());
            create.query = std::move(parsed);
            return Statement{std::move(create)};
        }
        if (!accept_symbol("("))
            return unexpected_token("AS or the columns in parentheses");
        do {
            QUARRY_TRY(column, name("a column name"));
            QUARRY_TRY(type, type_name());
            if (peek().is_word("not") || peek().is_word("null") || peek().is_word("primary") ||
                peek().is_word("unique") || peek().is_word("references") || peek().is_word("default") ||
                peek().is_word("check")) {
                return unsupported("a constraint of a column", "write only the name and the type",
                                   peek().where);
            }
            create.columns.push_back({std::move(column), std::move(type)});
        } while (accept_symbol(","));
        QUARRY_CHECK(expect_symbol(")"));
        return Statement{std::move(create)};
    }

    Result<Statement> drop_table() {
        QUARRY_CHECK(expect_word("table"));
        const bool if_exists = follows({"if", "exists"});
        if (if_exists)
            at_ += 2;
        QUARRY_TRY(table, name("a table name"));
        return Statement{DropTable{std::move(table), if_exists}};
    }

    Result<Statement> copy() {
        CopyFrom copy;
        QUARRY_TRY(table, name("a table name"));
        copy.table = std::move(table);
        if (peek().is_word("to"))
            return unsupported("COPY ... TO", "use the CSV output of the shell", peek().where);
        QUARRY_CHECK(expect_word("from"));
        if (peek().kind != TokenKind::string)
            return unexpected_token("the path of a file in single quotes");
        copy.path_where = peek().where;
        copy.path = advance().text;
        accept_word("with");
        if (!accept_symbol("("))
            return Statement{std::move(copy)};
        do {
            const Token& option = peek();
            if (accept_word("header")) {
                copy.header = !accept_word("false");
                if (copy.header)
                    accept_word("true");
            } else if (accept_word("delimiter")) {
                if (peek().kind != TokenKind::string || peek().text.size() != 1 || peek().text == "\"" ||
                    peek().text == "\n" || peek().text == "\r") {
                    return unexpected_token("one character in single quotes");
                }
                copy.delimiter = advance().text.front();
            } else if (accept_word("format")) {
                QUARRY_CHECK(expect_word("csv"));
            } else {
                if (option.kind != TokenKind::word)
                    return unexpected_token("HEADER, DELIMITER or FORMAT CSV");
                return unsupported("the option " + upper(option.text), "use HEADER, DELIMITER or FORMAT CSV",
                                   option.where);
            }
        } while (accept_symbol(","));
        QUARRY_CHECK(expect_symbol(")"));
        return Statement{std::move(copy)};
    }

    // ---- queries

    Result<QueryPtr> query() {
        const Nesting nesting(nesting_);
        QUARRY_CHECK(check_nesting());
        const SourceRange begin = peek().where;
        auto result = std::make_unique<Query>();
        if (accept_word("with")) {
            if (peek().is_word("recursive"))
                return unsupported("WITH RECURSIVE", "", peek().where);
            do {
                CommonTable table;
                QUARRY_TRY(table_name, name("a name for the subquery"));
                table.name = std::move(table_name);
                if (peek().is_symbol("(")) {
                    QUARRY_TRY(columns, name_list());
                    table.columns = std::move(columns);
                }
                QUARRY_CHECK(expect_word("as"));
                QUARRY_TRY(inner, parenthesised_query());
                table.query = std::move(inner);
                result->with.push_back(std::move(table));
            } while (accept_symbol(","));
        }
        while (true) {
            QUARRY_CHECK(select_block(*result));
            if (!accept_word("union"))
                break;
            if (!accept_word("all")) {
                return unsupported("UNION without ALL", "use SELECT DISTINCT over a UNION ALL", last_range());
            }
        }
        if (accept_word("order")) {
            QUARRY_CHECK(expect_word("by"));
            do {
                QUARRY_TRY(item, order_item());
                result->order_by.push_back(std::move(item));
            } while (accept_symbol(","));
        }
        if (accept_word("limit")) {
            QUARRY_TRY(limit, expression());
            result->limit = std::move(limit);
        }
        if (accept_word("offset")) {
            QUARRY_TRY(offset, expression());
            result->offset = std::move(offset);
        }
        result->where = since(begin);
        return result;
    }

    Result<QueryPtr> parenthesised_query() {
        QUARRY_CHECK(expect_symbol("("));
        QUARRY_TRY(inner, query());
        QUARRY_CHECK(expect_symbol(")"));
        return inner;
    }

    /// One SELECT, or a query in parentheses that is nothing more than that.
    Result<void> select_block(Query& result) {
        if (peek().is_symbol("(")) {
            const SourceRange begin = peek().where;
            QUARRY_TRY(inner, parenthesised_query());
            if (!inner->with.empty() || !inner->order_by.empty() || inner->limit || inner->offset) {
                return unsupported("WITH, ORDER BY or LIMIT inside of a part of UNION ALL",
                                   "put it into a subquery after FROM", since(begin));
            }
            std::ranges::move(inner->selects, std::back_inserter(result.selects));
            return {};
        }
        QUARRY_TRY(block, select());
        result.selects.push_back(std::move(block));
        return {};
    }

    Result<Select> select() {
        const SourceRange begin = peek().where;
        QUARRY_CHECK(expect_word("select"));
        Select result;
        if (accept_word("distinct")) {
            result.distinct = true;
            if (peek().is_word("on"))
                return unsupported("DISTINCT ON", "use GROUP BY", peek().where);
        } else {
            accept_word("all");
        }
        do {
            QUARRY_TRY(item, select_item());
            result.items.push_back(std::move(item));
        } while (accept_symbol(","));
        if (accept_word("from")) {
            do {
                QUARRY_TRY(table, table_with_joins());
                result.from.push_back(std::move(table));
            } while (accept_symbol(","));
        }
        if (accept_word("where")) {
            QUARRY_TRY(condition, expression());
            result.where = std::move(condition);
        }
        if (accept_word("group")) {
            QUARRY_CHECK(expect_word("by"));
            for (const std::string_view word : {"rollup", "cube", "grouping"}) {
                if (peek().is_word(word) && (peek(1).is_symbol("(") || word == "grouping")) {
                    return unsupported(upper(word), "join several queries with UNION ALL", peek().where);
                }
            }
            do {
                QUARRY_TRY(key, expression());
                result.group_by.push_back(std::move(key));
            } while (accept_symbol(","));
        }
        if (accept_word("having")) {
            QUARRY_TRY(condition, expression());
            result.having = std::move(condition);
        }
        result.range = since(begin);
        return result;
    }

    Result<std::optional<Name>> alias() {
        if (accept_word("as")) {
            QUARRY_TRY(given, name("a name after AS"));
            return std::optional(std::move(given));
        }
        if (!is_name(peek()))
            return std::optional<Name>();
        // These words are free as names but here they are a clause that is missing.
        for (const auto& [word, hint] : unsupported_clauses) {
            if (peek().is_word(word))
                return unsupported(upper(word), hint, peek().where);
        }
        const Token& token = advance();
        return std::optional(Name{token.text, token.where});
    }

    Result<SelectItem> select_item() {
        const SourceRange begin = peek().where;
        if (accept_symbol("*"))
            return SelectItem{make(Star{}, begin), std::nullopt};
        if (is_name(peek()) && peek(1).is_symbol(".") && peek(2).is_symbol("*")) {
            QUARRY_TRY(table, name("a table name"));
            at_ += 2;
            return SelectItem{make(Star{std::move(table)}, since(begin)), std::nullopt};
        }
        QUARRY_TRY(value, expression());
        QUARRY_TRY(given, alias());
        return SelectItem{std::move(value), std::move(given)};
    }

    Result<OrderItem> order_item() {
        OrderItem item;
        QUARRY_TRY(value, expression());
        item.expression = std::move(value);
        if (accept_word("desc")) {
            item.descending = true;
        } else {
            accept_word("asc");
        }
        if (accept_word("nulls")) {
            if (accept_word("first")) {
                item.nulls_first = true;
            } else if (accept_word("last")) {
                item.nulls_first = false;
            } else {
                return unexpected_token("FIRST or LAST");
            }
        }
        return item;
    }

    // ---- tables

    /// Whether the parenthesis here begins a query and not a join. Both can begin
    /// with more parentheses: ((SELECT ...) UNION ALL ...) and ((SELECT ...) AS t JOIN ...).
    [[nodiscard]] bool opens_query() const {
        std::size_t open = at_;
        while (tokens_[open + 1].is_symbol("(")) {
            ++open;
            const Token& next = tokens_[std::min(closing_[open] + 1, tokens_.size() - 1)];
            const bool goes_on = next.kind == TokenKind::end || next.is_symbol(")") ||
                                 next.is_word("union") || next.is_word("order") || next.is_word("limit") ||
                                 next.is_word("offset");
            if (!goes_on)
                return false;
        }
        return tokens_[open + 1].is_word("select") || tokens_[open + 1].is_word("with");
    }

    Result<TableReferencePtr> table_with_joins() {
        const SourceRange begin = peek().where;
        QUARRY_TRY(left, table());
        while (true) {
            JoinKind kind = JoinKind::inner;
            if (accept_word("cross")) {
                kind = JoinKind::cross;
            } else if (accept_word("inner")) {
                kind = JoinKind::inner;
            } else if (peek().is_word("left") || peek().is_word("right") || peek().is_word("full")) {
                const std::string word = advance().text;
                kind = word == "left" ? JoinKind::left : word == "right" ? JoinKind::right : JoinKind::full;
                accept_word("outer");
            } else if (!peek().is_word("join")) {
                if (peek().is_word("natural"))
                    return unexpected_token("JOIN");
                return left;
            }
            QUARRY_CHECK(expect_word("join"));
            QUARRY_TRY(right, table());
            Join node{kind, std::move(left), std::move(right), nullptr, {}};
            if (kind != JoinKind::cross) {
                if (accept_word("using")) {
                    QUARRY_TRY(columns, name_list());
                    node.using_list = std::move(columns);
                } else if (accept_word("on")) {
                    QUARRY_TRY(condition, expression());
                    node.condition = std::move(condition);
                } else {
                    return unexpected_token("ON or USING");
                }
            }
            left = std::make_unique<TableReference>(std::move(node), std::nullopt, std::vector<Name>{},
                                                    since(begin));
        }
    }

    Result<TableReferencePtr> table() {
        const SourceRange begin = peek().where;
        if (++tables_ > max_tables) {
            return fail(ErrorCode::limit, std::format("more than {} tables in one query", max_tables), {},
                        begin);
        }
        auto result = std::make_unique<TableReference>();
        if (peek().is_symbol("(")) {
            if (!opens_query()) {
                const Nesting nesting(nesting_);
                QUARRY_CHECK(check_nesting());
                advance();
                QUARRY_TRY(inner, table_with_joins());
                QUARRY_CHECK(expect_symbol(")"));
                return inner;
            }
            QUARRY_TRY(inner, parenthesised_query());
            result->node = DerivedTable{std::move(inner)};
        } else {
            QUARRY_TRY(table_name, name("a table name or a subquery"));
            if (peek().is_symbol("(")) {
                return unsupported("a function after FROM", "load files with COPY", since(begin));
            }
            result->node = NamedTable{std::move(table_name)};
        }
        QUARRY_TRY(given, alias());
        result->alias = std::move(given);
        if (result->alias && peek().is_symbol("(")) {
            QUARRY_TRY(columns, name_list());
            result->column_aliases = std::move(columns);
        }
        result->where = since(begin);
        return result;
    }

    // ---- expressions

    template <class Node>
    static ExpressionPtr make(Node node, SourceRange where, std::uint32_t depth = 1) {
        return std::make_unique<Expression>(Expression{std::move(node), where, depth});
    }
    /// A node above others. The limit is checked here, so no deeper tree ever exists.
    template <class Node>
    [[nodiscard]] Result<ExpressionPtr> above(Node node, SourceRange begin,
                                              std::initializer_list<std::uint32_t> depths) const {
        const std::uint32_t depth = std::max(depths) + 1;
        const SourceRange where = since(begin);
        if (depth > max_depth) {
            return fail(ErrorCode::limit, std::format("the expression has more than {} levels", max_depth),
                        "use IN for long lists of values", where);
        }
        return make(std::move(node), where, depth);
    }

    Result<ExpressionPtr> expression() {
        const Nesting nesting(nesting_);
        QUARRY_CHECK(check_nesting());
        return binary(1);
    }

    struct OperatorInfo {
        std::string_view text;
        BinaryOperator op;
        int precedence;
    };
    static constexpr int not_precedence = 3;
    static constexpr int comparison_precedence = 4;
    static constexpr int additive_precedence = 5;

    [[nodiscard]] const OperatorInfo* binary_operator() const {
        static constexpr auto operators = std::to_array<OperatorInfo>({
            {"or", BinaryOperator::logical_or, 1},
            {"and", BinaryOperator::logical_and, 2},
            {"=", BinaryOperator::equal, comparison_precedence},
            {"<>", BinaryOperator::not_equal, comparison_precedence},
            {"<", BinaryOperator::less, comparison_precedence},
            {"<=", BinaryOperator::less_equal, comparison_precedence},
            {">", BinaryOperator::greater, comparison_precedence},
            {">=", BinaryOperator::greater_equal, comparison_precedence},
            {"+", BinaryOperator::add, additive_precedence},
            {"-", BinaryOperator::subtract, additive_precedence},
            {"||", BinaryOperator::concatenate, additive_precedence},
            {"*", BinaryOperator::multiply, 6},
            {"/", BinaryOperator::divide, 6},
            {"%", BinaryOperator::modulo, 6},
        });
        const Token& token = peek();
        if (token.kind != TokenKind::word && token.kind != TokenKind::symbol)
            return nullptr;
        for (const OperatorInfo& info : operators) {
            if (info.text == token.text)
                return &info;
        }
        return nullptr;
    }

    /// Precedence climbing: reads operators that bind at least as strongly as `minimum`.
    Result<ExpressionPtr> binary(int minimum) {
        const SourceRange begin = peek().where;
        ExpressionPtr left;
        if (minimum <= not_precedence && peek().is_word("not") && !peek(1).is_word("exists")) {
            const Nesting nesting(nesting_);
            QUARRY_CHECK(check_nesting());
            advance();
            QUARRY_TRY(operand, binary(not_precedence));
            const std::uint32_t depth = operand->depth;
            QUARRY_TRY(negated, above(Unary{UnaryOperator::logical_not, std::move(operand)}, begin, {depth}));
            left = std::move(negated);
        } else {
            QUARRY_TRY(operand, unary());
            left = std::move(operand);
        }
        while (true) {
            if (minimum <= comparison_precedence && begins_predicate()) {
                QUARRY_TRY(next, predicate(std::move(left), begin));
                left = std::move(next);
                continue;
            }
            const OperatorInfo* info = binary_operator();
            if (info == nullptr || info->precedence < minimum)
                return left;
            advance();
            QUARRY_TRY(right, binary(info->precedence + 1));
            const std::uint32_t left_depth = left->depth;
            const std::uint32_t right_depth = right->depth;
            QUARRY_TRY(next, above(Binary{info->op, std::move(left), std::move(right)}, begin,
                                   {left_depth, right_depth}));
            left = std::move(next);
        }
    }

    [[nodiscard]] bool begins_predicate() const {
        const Token& token = peek().is_word("not") ? peek(1) : peek();
        return token.is_word("between") || token.is_word("in") || token.is_word("like") ||
               token.is_word("ilike") || token.is_word("similar") ||
               (peek().is_word("is") && &token == &peek());
    }

    /// IS NULL, BETWEEN, IN and LIKE.
    Result<ExpressionPtr> predicate(ExpressionPtr operand, SourceRange begin) {
        const std::uint32_t depth = operand->depth;
        if (accept_word("is")) {
            const bool negated = accept_word("not");
            if (!peek().is_word("null") && peek().kind == TokenKind::word) {
                return unsupported("IS " + upper(peek().text), "only IS NULL and IS NOT NULL", peek().where);
            }
            QUARRY_CHECK(expect_word("null"));
            return above(IsNull{std::move(operand), negated}, begin, {depth});
        }
        const bool negated = accept_word("not");
        if (accept_word("between")) {
            QUARRY_TRY(low, binary(additive_precedence));
            QUARRY_CHECK(expect_word("and"));
            QUARRY_TRY(high, binary(additive_precedence));
            const std::uint32_t low_depth = low->depth;
            const std::uint32_t high_depth = high->depth;
            return above(Between{std::move(operand), std::move(low), std::move(high), negated}, begin,
                         {depth, low_depth, high_depth});
        }
        if (accept_word("like")) {
            QUARRY_TRY(pattern, binary(additive_precedence));
            if (peek().is_word("escape"))
                return unsupported("ESCAPE", "", peek().where);
            const std::uint32_t pattern_depth = pattern->depth;
            return above(Like{std::move(operand), std::move(pattern), negated}, begin,
                         {depth, pattern_depth});
        }
        if (!accept_word("in"))
            return unsupported(upper(peek().text), "use LIKE", peek().where);
        if (!peek().is_symbol("("))
            return unexpected_token("(");
        if (peek(1).is_word("select") || peek(1).is_word("with")) {
            QUARRY_TRY(inner, parenthesised_query());
            return above(InQuery{std::move(operand), std::move(inner), negated}, begin, {depth});
        }
        advance();
        std::vector<ExpressionPtr> items;
        std::uint32_t deepest = depth;
        do {
            QUARRY_TRY(item, expression());
            deepest = std::max(deepest, item->depth);
            items.push_back(std::move(item));
        } while (accept_symbol(","));
        QUARRY_CHECK(expect_symbol(")"));
        return above(InList{std::move(operand), std::move(items), negated}, begin, {deepest});
    }

    Result<ExpressionPtr> unary() {
        const SourceRange begin = peek().where;
        if (peek().is_symbol("-") || peek().is_symbol("+")) {
            const Nesting nesting(nesting_);
            QUARRY_CHECK(check_nesting());
            const bool negative = advance().text == "-";
            QUARRY_TRY(operand, unary());
            if (!negative)
                return operand;
            // -5 is one number. Otherwise the smallest BIGINT could not be written.
            if (auto* literal = std::get_if<Literal>(&operand->node);
                literal != nullptr && !literal->text.starts_with('-') &&
                (literal->kind == LiteralKind::integer || literal->kind == LiteralKind::decimal ||
                 literal->kind == LiteralKind::real)) {
                literal->text.insert(0, "-");
                operand->where = since(begin);
                return operand;
            }
            const std::uint32_t depth = operand->depth;
            return above(Unary{UnaryOperator::negate, std::move(operand)}, begin, {depth});
        }
        QUARRY_TRY(value, primary());
        while (accept_symbol("::")) {
            QUARRY_TRY(type, type_name());
            const std::uint32_t depth = value->depth;
            QUARRY_TRY(converted, above(Cast{std::move(value), std::move(type)}, begin, {depth}));
            value = std::move(converted);
        }
        return value;
    }

    Result<ExpressionPtr> primary() {
        const Token& token = peek();
        const SourceRange begin = token.where;
        switch (token.kind) {
        case TokenKind::integer:
            return literal(LiteralKind::integer);
        case TokenKind::decimal:
            return literal(LiteralKind::decimal);
        case TokenKind::real:
            return literal(LiteralKind::real);
        case TokenKind::string:
            return literal(LiteralKind::string);
        case TokenKind::symbol: {
            if (!token.is_symbol("("))
                return unexpected_token("a value");
            if (peek(1).is_word("select") || peek(1).is_word("with")) {
                QUARRY_TRY(inner, parenthesised_query());
                return make(ScalarQuery{std::move(inner)}, since(begin));
            }
            advance();
            QUARRY_TRY(inner, expression());
            if (peek().is_symbol(",")) {
                return unsupported("a row of several values", "compare the values one by one", since(begin));
            }
            QUARRY_CHECK(expect_symbol(")"));
            return inner;
        }
        case TokenKind::word:
            if (token.text == "null")
                return literal(LiteralKind::null);
            if (token.text == "true" || token.text == "false")
                return literal(LiteralKind::boolean);
            if (token.text == "case")
                return case_expression();
            if (token.text == "cast")
                return cast();
            if (token.text == "exists" || token.text == "not")
                return exists();
            if (token.text == "extract" && peek(1).is_symbol("("))
                return extract();
            if (token.text == "interval" && (peek(1).kind == TokenKind::string ||
                                             peek(1).kind == TokenKind::integer || peek(1).is_symbol("-"))) {
                return interval();
            }
            if (token.text == "substring" && peek(1).is_symbol("("))
                return substring();
            if ((token.text == "date" || token.text == "timestamp") && peek(1).kind == TokenKind::string) {
                TypeName type{token.text, {}, token.where};
                advance();
                QUARRY_TRY(text, literal(LiteralKind::string));
                return above(Cast{std::move(text), std::move(type)}, begin, {1});
            }
            break;
        default:
            break;
        }
        return name_or_call();
    }

    Result<ExpressionPtr> literal(LiteralKind kind) {
        const Token& token = advance();
        return make(Literal{kind, token.text}, token.where);
    }

    Result<ExpressionPtr> name_or_call() {
        const SourceRange begin = peek().where;
        const bool quoted = peek().kind == TokenKind::quoted_name;
        QUARRY_TRY(first, name("a value"));
        if (accept_symbol(".")) {
            QUARRY_TRY(column, name("a column name"));
            if (peek().is_symbol("."))
                return unsupported("a name with a schema", "", since(begin));
            return make(ColumnName{std::move(first), std::move(column)}, since(begin));
        }
        if (quoted || !peek().is_symbol("("))
            return make(ColumnName{std::nullopt, std::move(first)}, begin);

        advance();
        Call call{std::move(first), {}, false, false};
        std::uint32_t deepest = 0;
        if (accept_symbol("*")) {
            call.star = true;
        } else if (!peek().is_symbol(")")) {
            call.distinct = accept_word("distinct");
            if (!call.distinct)
                accept_word("all");
            do {
                QUARRY_TRY(argument, expression());
                deepest = std::max(deepest, argument->depth);
                call.arguments.push_back(std::move(argument));
            } while (accept_symbol(","));
        }
        QUARRY_CHECK(expect_symbol(")"));
        if (peek().is_word("over") || (peek().is_word("filter") && peek(1).is_symbol("("))) {
            return unexpected_token("an operator");
        }
        return above(std::move(call), begin, {deepest});
    }

    Result<ExpressionPtr> case_expression() {
        const SourceRange begin = advance().where;
        Case result;
        std::uint32_t deepest = 0;
        if (!peek().is_word("when")) {
            QUARRY_TRY(operand, expression());
            deepest = operand->depth;
            result.operand = std::move(operand);
        }
        while (accept_word("when")) {
            QUARRY_TRY(condition, expression());
            QUARRY_CHECK(expect_word("then"));
            QUARRY_TRY(value, expression());
            deepest = std::max({deepest, condition->depth, value->depth});
            result.branches.push_back({std::move(condition), std::move(value)});
        }
        if (result.branches.empty())
            return unexpected_token("WHEN");
        if (accept_word("else")) {
            QUARRY_TRY(value, expression());
            deepest = std::max(deepest, value->depth);
            result.otherwise = std::move(value);
        }
        QUARRY_CHECK(expect_word("end"));
        return above(std::move(result), begin, {deepest});
    }

    Result<ExpressionPtr> cast() {
        const SourceRange begin = advance().where;
        QUARRY_CHECK(expect_symbol("("));
        QUARRY_TRY(operand, expression());
        QUARRY_CHECK(expect_word("as"));
        QUARRY_TRY(type, type_name());
        QUARRY_CHECK(expect_symbol(")"));
        const std::uint32_t depth = operand->depth;
        return above(Cast{std::move(operand), std::move(type)}, begin, {depth});
    }

    /// Also reads NOT EXISTS, which binds more strongly than other uses of NOT.
    Result<ExpressionPtr> exists() {
        const SourceRange begin = peek().where;
        const bool negated = accept_word("not");
        QUARRY_CHECK(expect_word("exists"));
        QUARRY_TRY(inner, parenthesised_query());
        ExpressionPtr result = make(Exists{std::move(inner)}, since(begin));
        if (!negated)
            return result;
        return above(Unary{UnaryOperator::logical_not, std::move(result)}, begin, {1});
    }

    Result<DateField> date_field() {
        static constexpr std::array<std::string_view, 6> fields{"year", "month",  "day",
                                                                "hour", "minute", "second"};
        const Token& token = peek();
        if (token.kind == TokenKind::word || token.kind == TokenKind::string) {
            for (std::size_t index = 0; index < fields.size(); ++index) {
                if (token.text == fields.at(index) || token.text == std::string(fields.at(index)) + "s") {
                    advance();
                    return static_cast<DateField>(index);
                }
            }
        }
        return unexpected_token("YEAR, MONTH, DAY, HOUR, MINUTE or SECOND");
    }

    Result<ExpressionPtr> extract() {
        const SourceRange begin = advance().where;
        QUARRY_CHECK(expect_symbol("("));
        DateField field{};
        QUARRY_ASSIGN(field, date_field());
        QUARRY_CHECK(expect_word("from"));
        QUARRY_TRY(operand, expression());
        QUARRY_CHECK(expect_symbol(")"));
        const std::uint32_t depth = operand->depth;
        return above(Extract{field, std::move(operand)}, begin, {depth});
    }

    /// SUBSTRING(text FROM 1 FOR 2) means the same as SUBSTRING(text, 1, 2).
    Result<ExpressionPtr> substring() {
        const SourceRange begin = peek().where;
        Call call{Name{peek().text, begin}, {}, false, false};
        advance();
        QUARRY_CHECK(expect_symbol("("));
        QUARRY_TRY(text, expression());
        std::uint32_t deepest = text->depth;
        call.arguments.push_back(std::move(text));
        const bool words = accept_word("from");
        while (words ? call.arguments.size() == 1 || accept_word("for") : accept_symbol(",")) {
            QUARRY_TRY(argument, expression());
            deepest = std::max(deepest, argument->depth);
            call.arguments.push_back(std::move(argument));
            if (words && call.arguments.size() == 3)
                break;
        }
        QUARRY_CHECK(expect_symbol(")"));
        return above(std::move(call), begin, {deepest});
    }

    /// INTERVAL '3' MONTH, INTERVAL 3 MONTH and INTERVAL '3 months'.
    Result<ExpressionPtr> interval() {
        const SourceRange begin = advance().where;
        const bool minus = accept_symbol("-");
        const Token& token = peek();
        std::string_view text = token.text;
        std::int64_t count = 0;
        const auto [rest, problem] = std::from_chars(text.data(), text.data() + text.size(), count);
        if ((token.kind != TokenKind::string && token.kind != TokenKind::integer) || problem != std::errc()) {
            return unexpected_token("a whole number");
        }
        text.remove_prefix(static_cast<std::size_t>(rest - text.data()));
        DateField field{};
        if (text.empty()) {
            advance();
            QUARRY_ASSIGN(field, date_field());
        } else {
            // The unit is inside of the text, so it is read as if it was written after it.
            QUARRY_TRY(inner, tokenize(text));
            if (inner.size() != 2)
                return unexpected_token("one number and one unit, as in '3 months'");
            inner.front().where = token.where;
            Parser unit(std::move(inner));
            QUARRY_ASSIGN(field, unit.date_field());
            advance();
        }
        return make(Interval{minus ? -count : count, field}, since(begin));
    }

    Result<TypeName> type_name() {
        const SourceRange begin = peek().where;
        QUARRY_TRY(type, name("a type"));
        TypeName result{std::move(type.text), {}, {}};
        if (result.name == "double")
            accept_word("precision");
        if (accept_symbol("(")) {
            do {
                std::uint32_t value = 0;
                const Token& token = peek();
                const char* end = token.text.data() + token.text.size();
                if (token.kind != TokenKind::integer || std::from_chars(token.text.data(), end, value) !=
                                                            std::from_chars_result{end, std::errc()}) {
                    return unexpected_token("a small whole number");
                }
                advance();
                result.parameters.push_back(value);
            } while (accept_symbol(","));
            QUARRY_CHECK(expect_symbol(")"));
        }
        result.where = since(begin);
        return result;
    }

    std::vector<Token> tokens_;
    std::vector<std::size_t> closing_; // for each ( the place of its )
    std::size_t at_ = 0;
    std::uint32_t nesting_ = 0;
    std::size_t tables_ = 0;
};

} // namespace

Result<std::vector<Statement>> parse(std::string_view text) {
    static_assert(std::ranges::is_sorted(reserved));
    QUARRY_TRY(tokens, tokenize(text));
    return Parser(std::move(tokens)).statements();
}

Result<Statement> parse_one(std::string_view text) {
    QUARRY_TRY(statements, parse(text));
    if (statements.size() == 1)
        return std::move(statements.front());
    return fail(ErrorCode::syntax,
                statements.empty() ? "the query is empty" : "only one statement can be run at a time");
}

std::string name_text(std::string_view name) {
    const auto is_plain = [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
    };
    if (!name.empty() && !(name.front() >= '0' && name.front() <= '9') &&
        std::ranges::all_of(name, is_plain) && !std::ranges::binary_search(reserved, lower_case(name)))
        return std::string(name);
    std::string result = "\"";
    for (const char c : name) {
        if (c == '"')
            result += '"';
        result += c;
    }
    return result + '"';
}

Result<TypeName> parse_type(std::string_view text) {
    QUARRY_TRY(tokens, tokenize(text));
    return Parser(std::move(tokens)).only_type();
}

} // namespace quarry::sql

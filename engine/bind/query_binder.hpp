#pragma once

#include "engine/bind/plan.hpp"
#include "engine/bind/scope.hpp"
#include "engine/sql/ast.hpp"
#include "engine/storage/catalogue.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

/// How queries inside of queries are bound. Only for the binder.
namespace quarry::bind {

/// How many tables and subqueries one statement may have, counting a table of WITH
/// each time it is used. Everything after the binder uses recursion over the plan.
inline constexpr std::size_t max_parts = 250;

/// Binds one statement.
class QueryBinder {
  public:
    QueryBinder(std::string_view text, const storage::Catalogue& catalogue)
        : text_(text), catalogue_(catalogue) {}

    /// `outer` is the scope around a subquery. With `keep_null` a column can have the type NULL.
    [[nodiscard]] Result<PlanPtr> query(const sql::Query& query, const Scope* outer,
                                        const CommonTables* tables, bool keep_null);
    /// Binds a subquery that is used as a value and adds it to the subqueries of `binder`.
    [[nodiscard]] Result<Expression> subquery(const sql::Expression& expression, ExpressionBinder& binder);

    [[nodiscard]] ColumnIds& ids() { return ids_; }

    /// Counts the levels of recursion while it lives.
    class Level {
      public:
        Level(QueryBinder& binder, std::uint32_t levels) : binder_(binder), levels_(levels) {
            binder.levels_ += levels;
        }
        ~Level() { binder_.levels_ -= levels_; }
        Level(const Level&) = delete;
        Level& operator=(const Level&) = delete;
        Level(Level&&) = delete;
        Level& operator=(Level&&) = delete;

      private:
        QueryBinder& binder_;
        std::uint32_t levels_;
    };
    /// Fails if there are too many levels for the stack, with `more` below this one.
    [[nodiscard]] Result<void> check_level(SourceRange where, std::size_t more = 0) const;

  private:
    /// The tables of a FROM, and what their columns are called.
    struct Tables {
        PlanPtr plan;
        std::vector<Scope::Entry> columns;
    };
    struct Condition {
        Expression value;
        std::vector<Subquery> subqueries;
    };
    struct OrderKey {
        std::size_t position; // in the SELECT list, with what was added to it
        const sql::OrderItem* item;
    };
    struct Item {
        Expression value;
        std::string name;
    };

    [[nodiscard]] Result<void> count_part(SourceRange where);
    [[nodiscard]] Result<PlanPtr> body(const sql::Query& query, const Scope* outer,
                                       const CommonTables* tables, bool keep_null);
    [[nodiscard]] Result<PlanPtr> select(const sql::Select& select,
                                         const std::vector<sql::OrderItem>& order_by, const Scope* outer,
                                         const CommonTables* tables, bool keep_null);
    [[nodiscard]] Result<PlanPtr> union_all(const sql::Query& query, const Scope* outer,
                                            const CommonTables* tables);

    [[nodiscard]] Result<Tables> from(const sql::Select& select, const Scope& around);
    [[nodiscard]] Result<Tables> table(const sql::TableReference& reference, const Scope& around);
    [[nodiscard]] Result<Tables> named_table(const sql::Name& name, const sql::TableReference& reference,
                                             const Scope& around);
    /// `first` are the names that WITH gives.
    [[nodiscard]] static Result<Tables> name_columns(PlanPtr plan, const std::string& name,
                                                     const std::vector<sql::Name>& first,
                                                     const sql::TableReference& reference);
    [[nodiscard]] Result<Tables> join(const sql::Join& node, SourceRange where, const Scope& around);
    [[nodiscard]] Result<Tables> join_on(const sql::Join& node, Tables left, Tables right,
                                         const Scope& around);
    [[nodiscard]] Result<Tables> join_using(const sql::Join& node, Tables left, Tables right,
                                            const Scope& around);

    /// Splits at AND and binds every part, so that a subquery only runs for rows
    /// that the parts before it leave.
    [[nodiscard]] static Result<std::vector<Condition>> bind_conditions(const sql::Expression& condition,
                                                                        ExpressionBinder binder);
    [[nodiscard]] static PlanPtr add_conditions(PlanPtr plan, std::vector<Condition> conditions);
    [[nodiscard]] static PlanPtr add_subqueries(PlanPtr plan, std::vector<Subquery> subqueries);

    [[nodiscard]] Result<void> bind_items(const sql::Select& select, ExpressionBinder& binder, bool keep_null,
                                          std::vector<Item>& items) const;
    [[nodiscard]] Result<std::vector<OrderKey>> order_keys(const sql::Select& select,
                                                           const std::vector<sql::OrderItem>& order_by,
                                                           ExpressionBinder& binder,
                                                           std::vector<Item>& items) const;
    [[nodiscard]] static Result<std::vector<Expression>> group_by(const sql::Select& select,
                                                                  ExpressionBinder& binder);
    [[nodiscard]] PlanPtr project(PlanPtr input, std::vector<Item> items);
    [[nodiscard]] static PlanPtr sort(PlanPtr input, const std::vector<OrderKey>& keys);
    [[nodiscard]] std::string title(const sql::Expression& expression) const;

    std::string_view text_;
    const storage::Catalogue& catalogue_;
    ColumnIds ids_;
    std::uint32_t levels_ = 0;
    std::size_t parts_ = 0;
};

} // namespace quarry::bind

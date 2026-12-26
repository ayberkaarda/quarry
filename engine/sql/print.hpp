#pragma once

#include "engine/sql/ast.hpp"

#include <string>
#include <string_view>

namespace quarry::sql {

/// SQL that is read back as the same tree. Every operator has parentheses, so
/// the text shows how the parser understood the query. A long chain of operators
/// can therefore have more levels of parentheses than the parser accepts.
[[nodiscard]] std::string print(const Statement& statement);
[[nodiscard]] std::string print(const Query& query);
[[nodiscard]] std::string print(const Expression& expression);

[[nodiscard]] std::string_view symbol(BinaryOperator op);
[[nodiscard]] std::string_view name(DateField field);

} // namespace quarry::sql

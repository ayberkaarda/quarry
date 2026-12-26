#pragma once

#include "engine/sql/ast.hpp"

#include <string_view>
#include <vector>

namespace quarry::sql {

/// How deep parentheses and subqueries may be nested.
inline constexpr std::uint32_t max_nesting = 100;
/// How many levels the tree of an expression may have. a + b + c has three.
/// Everything after the parser may therefore use recursion.
inline constexpr std::uint32_t max_depth = 500;

/// Reads statements that are separated by semicolons.
[[nodiscard]] Result<std::vector<Statement>> parse(std::string_view text);

/// Reads exactly one statement.
[[nodiscard]] Result<Statement> parse_one(std::string_view text);

/// Reads a type like DECIMAL(15,2) and nothing after it.
[[nodiscard]] Result<TypeName> parse_type(std::string_view text);

} // namespace quarry::sql

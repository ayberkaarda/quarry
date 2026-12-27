#pragma once

#include "engine/sql/ast.hpp"

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace quarry::sql {

/// One part of a query, for people who want to see how it was read.
struct SyntaxNode {
    std::string_view kind; // "select", "join", "operator", "column" and so on
    std::string text;      // what tells it from others of its kind, or empty
    std::size_t depth = 0; // the parts of a node follow it and are one deeper
    SourceRange where;     // in the text of the query
};

/// The tree of a query. Parentheses are not in it, because the tree says the same.
[[nodiscard]] std::vector<SyntaxNode> syntax_of(const Query& query);

} // namespace quarry::sql

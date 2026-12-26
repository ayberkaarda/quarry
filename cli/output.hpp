#pragma once

#include "engine/api/database.hpp"

#include <cstdint>
#include <string>

namespace quarry::cli {

enum class Format : std::uint8_t { table, csv, json };

/// All rows of a result as text, with a line break at the end.
[[nodiscard]] std::string render(QueryResult& result, Format format);

/// The message, the line with a mark below the place, and the hint.
[[nodiscard]] std::string render(const Error& error, std::string_view query);

/// What the loader found out about a file: names, types and the first rows that do not fit.
[[nodiscard]] std::string render(const storage::CsvShape& shape);
[[nodiscard]] std::string render(const storage::CsvLoad& load);

} // namespace quarry::cli

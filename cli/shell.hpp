#pragma once

#include "engine/api/database.hpp"
#include "output.hpp"

#include <string_view>

namespace quarry::cli {

void write_out(std::string_view text);

/// Reads statements until the end of the input or .quit. A statement ends with a
/// semicolon at the end of a line. Without a terminal there is no prompt, and
/// the first error ends the shell with 1.
[[nodiscard]] int run_shell(const Database& database, Format format);

} // namespace quarry::cli

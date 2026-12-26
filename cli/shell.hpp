#pragma once

#include "engine/api/database.hpp"
#include "output.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace quarry::cli {

/// Input and output keep every byte, also on Windows: a line break inside of a
/// value stays as it is, and the byte 0x1A does not end the input. A terminal
/// keeps its usual mode, so that Ctrl+Z ends the shell there.
void use_binary_streams();

void write_out(std::string_view text);

/// Reads statements until the end of the input or .quit. A statement ends with a
/// semicolon at the end of a line. Without a terminal there is no prompt, and
/// the first error ends the shell with 1. If the database has a file, it is saved after
/// each input. `orders` are for the joins, see Connection::set_join_orders.
[[nodiscard]] int run_shell(Database& database, Format format, const std::vector<std::string>& orders);

} // namespace quarry::cli

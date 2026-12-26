#pragma once

#include "engine/common/error.hpp"

#include <string>

namespace quarry::storage {

/// The whole content of a file. The path is UTF-8.
[[nodiscard]] Result<std::string> read_file(const std::string& path);

} // namespace quarry::storage

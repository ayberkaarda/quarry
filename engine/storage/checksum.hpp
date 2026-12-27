#pragma once

#include <cstdint>
#include <string_view>

namespace quarry::storage {

/// CRC-32C, the checksum of Castagnoli: polynomial 0x1EDC6F41, bits reflected,
/// begins with all bits set and is inverted at the end. It finds every change of a
/// single byte and every group of wrong bits that is not longer than 32 bits. `before` is the checksum
/// of bytes in front of these, so that both together get theirs.
[[nodiscard]] std::uint32_t checksum(std::string_view bytes, std::uint32_t before = 0);

} // namespace quarry::storage

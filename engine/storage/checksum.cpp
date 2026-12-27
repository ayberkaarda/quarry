#include "engine/storage/checksum.hpp"

#include "engine/common/bytes.hpp"

#include <array>
#include <cstddef>

namespace quarry::storage {

namespace {

using Table = std::array<std::uint32_t, 256>;

/// Table 0 moves the checksum on by one byte, table n by n more bytes of zeros.
constexpr std::array<Table, 8> tables = [] {
    std::array<Table, 8> result{};
    for (std::uint32_t byte = 0; byte < 256; ++byte) {
        std::uint32_t value = byte;
        for (int bit = 0; bit < 8; ++bit)
            value = (value >> 1U) ^ ((value & 1U) != 0 ? 0x82f6'3b78U : 0U);
        result[0][byte] = value;
    }
    for (std::size_t table = 1; table < result.size(); ++table) {
        for (std::size_t byte = 0; byte < 256; ++byte) {
            const std::uint32_t before = result[table - 1][byte];
            result[table][byte] = (before >> 8U) ^ result[0][before & 0xffU];
        }
    }
    return result;
}();

} // namespace

std::uint32_t checksum(std::string_view bytes, std::uint32_t before) {
    std::uint32_t value = ~before;
    // Eight bytes at once, each with its own table.
    while (bytes.size() >= 8) {
        const std::uint64_t word = load<std::uint64_t>(bytes) ^ value;
        value = 0;
        for (std::size_t index = 0; index < 8; ++index)
            value ^= tables[7 - index][(word >> (8 * index)) & 0xffU];
        bytes.remove_prefix(8);
    }
    for (const char byte : bytes)
        value = (value >> 8U) ^ tables[0][(value ^ static_cast<unsigned char>(byte)) & 0xffU];
    return ~value;
}

} // namespace quarry::storage

#pragma once

#include "engine/common/int128.hpp"

#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <type_traits>

/// Numbers as bytes, the lowest byte first, whatever the machine does. Files are
/// made of these.
namespace quarry {

/// Bytes of a value. A number of 128 bits has its low half first.
template <class T>
inline constexpr std::size_t stored_size = std::is_same_v<T, Int128> ? 16 : sizeof(T);

template <class T>
void store(char* to, T value) {
    if constexpr (std::is_same_v<T, Int128>) {
        store(to, value.low());
        store(to + 8, static_cast<std::uint64_t>(value.high()));
    } else if constexpr (std::is_same_v<T, double>) {
        store(to, std::bit_cast<std::uint64_t>(value));
    } else {
        if constexpr (std::endian::native == std::endian::big)
            value = std::byteswap(value);
        std::memcpy(to, &value, sizeof(T));
    }
}

template <class T>
[[nodiscard]] T load(const char* from) {
    if constexpr (std::is_same_v<T, Int128>) {
        const auto high = load<std::uint64_t>(from + 8);
        return {static_cast<std::int64_t>(high), load<std::uint64_t>(from)};
    } else if constexpr (std::is_same_v<T, double>) {
        return std::bit_cast<double>(load<std::uint64_t>(from));
    } else {
        T value{};
        std::memcpy(&value, from, sizeof(T));
        if constexpr (std::endian::native == std::endian::big)
            value = std::byteswap(value);
        return value;
    }
}

/// The value at the beginning of a text that is long enough.
template <class T>
[[nodiscard]] T load(std::string_view bytes) {
    return load<T>(bytes.data()); // NOLINT(bugprone-suspicious-stringview-data-usage)
}

template <class T>
void put(std::string& out, T value) {
    const std::size_t at = out.size();
    out.resize(at + stored_size<T>);
    store(out.data() + at, value);
}
/// The length with 32 bits and then the bytes.
inline void put_text(std::string& out, std::string_view text) {
    put(out, static_cast<std::uint32_t>(text.size()));
    out += text;
}

/// Reads bytes that nobody has checked. After the first thing that is not there
/// everything is zero or empty, and `failed` says so. So a list of numbers can be
/// read first and be checked once, but a count has to be checked before it is used.
class ByteReader {
  public:
    explicit ByteReader(std::string_view bytes) : rest_(bytes) {}

    template <class T>
    [[nodiscard]] T take() {
        const std::string_view bytes = take_bytes(stored_size<T>);
        return failed_ ? T{} : load<T>(bytes);
    }
    [[nodiscard]] std::string_view take_bytes(std::uint64_t count) {
        if (count > rest_.size()) {
            fail();
            return {};
        }
        const std::string_view bytes = rest_.substr(0, static_cast<std::size_t>(count));
        rest_.remove_prefix(bytes.size());
        return bytes;
    }
    [[nodiscard]] std::string_view take_text() { return take_bytes(take<std::uint32_t>()); }
    /// A number of things that need at least `smallest` bytes each. More than the
    /// rest has room for is a failure, so the count is safe for an allocation.
    [[nodiscard]] std::size_t take_count(std::size_t smallest) {
        const auto count = take<std::uint32_t>();
        if (count > rest_.size() / smallest) {
            fail();
            return 0;
        }
        return count;
    }

    void fail() {
        failed_ = true;
        rest_ = {};
    }
    [[nodiscard]] bool failed() const { return failed_; }
    [[nodiscard]] std::string_view rest() const { return rest_; }
    [[nodiscard]] bool at_end() const { return rest_.empty(); }

  private:
    std::string_view rest_;
    bool failed_ = false;
};

} // namespace quarry

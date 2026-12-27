#pragma once

#include "engine/common/error.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

/// What file.cpp and spill.cpp need from the system. Nobody else includes this.
namespace quarry::storage {

/// From UTF-8.
[[nodiscard]] std::filesystem::path path_of(const std::string& text);

[[nodiscard]] std::unexpected<Error> cannot(std::string_view verb, const std::string& path,
                                            std::string_view reason);

/// What the system says about its last mistake, without a full stop.
[[nodiscard]] std::string last_problem();

/// An open file of the system, closed at the end.
class Handle {
  public:
#ifdef _WIN32
    using Raw = HANDLE;
    static Raw none() { return INVALID_HANDLE_VALUE; }
#else
    using Raw = int;
    static Raw none() { return -1; }
#endif
    static void close(Raw raw);

    explicit Handle(Raw raw) : raw_(raw) {}
    Handle(Handle&& other) noexcept : raw_(std::exchange(other.raw_, none())) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle& operator=(Handle&& other) noexcept {
        std::swap(raw_, other.raw_);
        return *this;
    }
    ~Handle() { reset(); }

    void reset() {
        if (raw_ != none())
            close(raw_);
        raw_ = none();
    }
    [[nodiscard]] Raw get() const { return raw_; }
    explicit operator bool() const { return raw_ != none(); }

  private:
    Raw raw_;
};

/// Reads up to `count` bytes at a place, or the next ones without one, as from a
/// pipe. Zero is the end, and nothing is a mistake.
[[nodiscard]] std::optional<std::size_t> read_some(const Handle& file, std::optional<std::uint64_t> offset,
                                                   char* into, std::size_t count);

/// Writes some of the bytes at a place, or behind the last ones without one. Nothing is a mistake.
[[nodiscard]] std::optional<std::size_t> write_some(const Handle& file, std::optional<std::uint64_t> offset,
                                                    std::string_view bytes);

} // namespace quarry::storage

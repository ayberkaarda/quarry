#include "engine/storage/system_file.hpp"

#include <algorithm>
#include <cerrno>
#include <format>
#include <system_error>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace quarry::storage {

namespace {

constexpr std::size_t most_at_once = std::size_t{1} << 30U;

#ifdef _WIN32
OVERLAPPED place_of(std::uint64_t offset) {
    OVERLAPPED place{};
    place.Offset = static_cast<DWORD>(offset & 0xffff'ffffU);
    place.OffsetHigh = static_cast<DWORD>(offset >> 32U);
    return place;
}
#endif

} // namespace

std::filesystem::path path_of(const std::string& text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

std::unexpected<Error> cannot(std::string_view verb, const std::string& path, std::string_view reason) {
    return fail(ErrorCode::file, std::format("{} cannot be {}: {}", path, verb, reason));
}

std::string last_problem() {
#ifdef _WIN32
    const std::error_code code(static_cast<int>(GetLastError()), std::system_category());
    if (code.value() == ERROR_DISK_FULL || code.value() == ERROR_HANDLE_DISK_FULL)
        return "the disk is full";
    if (code.value() == ERROR_ACCESS_DENIED)
        return "the system does not allow it";
    if (code.value() == ERROR_SHARING_VIOLATION)
        return "another program uses it";
    return std::format("error {} of the system", code.value()); // its text is in the language of the system
#else
    const int code = errno;
    if (code == ENOSPC)
        return "the disk is full";
    if (code == EACCES || code == EPERM)
        return "the system does not allow it";
    return std::generic_category().message(code);
#endif
}

void Handle::close(Raw raw) {
#ifdef _WIN32
    static_cast<void>(CloseHandle(raw));
#else
    static_cast<void>(::close(raw));
#endif
}

std::optional<std::size_t> read_some(const Handle& file, std::optional<std::uint64_t> offset, char* into,
                                     std::size_t count) {
    count = std::min(count, most_at_once);
#ifdef _WIN32
    OVERLAPPED place = place_of(offset.value_or(0));
    DWORD done = 0;
    if (ReadFile(file.get(), into, static_cast<DWORD>(count), &done, offset ? &place : nullptr) != 0)
        return done;
    const DWORD problem = GetLastError();
    return problem == ERROR_HANDLE_EOF || problem == ERROR_BROKEN_PIPE ? std::optional<std::size_t>(0)
                                                                       : std::nullopt;
#else
    while (true) {
        const ssize_t done = offset ? ::pread(file.get(), into, count, static_cast<off_t>(*offset))
                                    : ::read(file.get(), into, count);
        if (done >= 0)
            return static_cast<std::size_t>(done);
        if (errno != EINTR)
            return std::nullopt;
    }
#endif
}

std::optional<std::size_t> write_some(const Handle& file, std::optional<std::uint64_t> offset,
                                      std::string_view bytes) {
    const std::size_t count = std::min(bytes.size(), most_at_once);
#ifdef _WIN32
    OVERLAPPED place = place_of(offset.value_or(0));
    DWORD done = 0;
    if (WriteFile(file.get(), bytes.data(), static_cast<DWORD>(count), &done, offset ? &place : nullptr) == 0)
        return std::nullopt;
    return done;
#else
    while (true) {
        const ssize_t done = offset ? ::pwrite(file.get(), bytes.data(), count, static_cast<off_t>(*offset))
                                    : ::write(file.get(), bytes.data(), count);
        if (done >= 0)
            return static_cast<std::size_t>(done);
        if (errno != EINTR)
            return std::nullopt;
    }
#endif
}

} // namespace quarry::storage

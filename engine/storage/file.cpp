#include "engine/storage/file.hpp"

#include "engine/common/utf8.hpp"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <format>
#include <limits>
#include <optional>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace quarry::storage {

namespace {

std::filesystem::path path_of(const std::string& text) {
    return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

std::unexpected<Error> cannot(std::string_view verb, const std::string& path, std::string_view reason) {
    return fail(ErrorCode::file, std::format("{} cannot be {}: {}", path, verb, reason));
}

/// What the system says about its last mistake, without a full stop.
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

/// An open file of the system, closed at the end.
class Handle {
  public:
#ifdef _WIN32
    using Raw = HANDLE;
    static Raw none() { return INVALID_HANDLE_VALUE; }
    static void close(Raw raw) { static_cast<void>(CloseHandle(raw)); }
#else
    using Raw = int;
    static Raw none() { return -1; }
    static void close(Raw raw) { static_cast<void>(::close(raw)); }
#endif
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

Handle open_to_read(const std::filesystem::path& path) {
#ifdef _WIN32
    // Others may give the name to another file while this one is read.
    return Handle(CreateFileW(path.c_str(), GENERIC_READ,
                              FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr));
#else
    return Handle(::open(path.c_str(), O_RDONLY | O_CLOEXEC));
#endif
}

std::optional<std::uint64_t> size_of(const Handle& file) {
#ifdef _WIN32
    LARGE_INTEGER size;
    if (GetFileSizeEx(file.get(), &size) == 0)
        return std::nullopt;
    return static_cast<std::uint64_t>(size.QuadPart);
#else
    struct stat facts{};
    if (::fstat(file.get(), &facts) != 0)
        return std::nullopt;
    return static_cast<std::uint64_t>(facts.st_size);
#endif
}

/// Reads up to `count` bytes at a place, or the next ones without one, as from a
/// pipe. Zero is the end, and nothing is a mistake.
std::optional<std::size_t> read_some(const Handle& file, std::optional<std::uint64_t> offset, char* into,
                                     std::size_t count) {
    count = std::min(count, std::size_t{1} << 30U);
#ifdef _WIN32
    OVERLAPPED place{};
    if (offset) {
        place.Offset = static_cast<DWORD>(*offset & 0xffff'ffffU);
        place.OffsetHigh = static_cast<DWORD>(*offset >> 32U);
    }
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

class FileSource : public ByteSource {
  public:
    FileSource(Handle file, std::uint64_t size, std::string name)
        : file_(std::move(file)), size_(size), name_(std::move(name)) {}

    [[nodiscard]] std::uint64_t size() const override { return size_; }
    [[nodiscard]] const std::string& name() const override { return name_; }

  private:
    [[nodiscard]] Result<void> read_at(std::uint64_t offset, std::string& into) const override {
        std::size_t done = 0;
        while (done < into.size()) {
            const auto count = read_some(file_, offset + done, into.data() + done, into.size() - done);
            if (!count)
                return cannot("read", name_, last_problem());
            if (*count == 0)
                return cannot("read", name_, "it has become shorter");
            done += *count;
        }
        return {};
    }

    Handle file_;
    std::uint64_t size_;
    std::string name_;
};

class MemorySource : public ByteSource {
  public:
    MemorySource(std::string bytes, std::string name) : bytes_(std::move(bytes)), name_(std::move(name)) {}

    [[nodiscard]] std::uint64_t size() const override { return bytes_.size(); }
    [[nodiscard]] const std::string& name() const override { return name_; }

  private:
    [[nodiscard]] Result<void> read_at(std::uint64_t offset, std::string& into) const override {
        std::ranges::copy(std::string_view(bytes_).substr(static_cast<std::size_t>(offset), into.size()),
                          into.begin());
        return {};
    }

    std::string bytes_;
    std::string name_;
};

/// Opens a file that is there, or says why not.
Result<Handle> open_existing(const std::string& path) {
    if (utf8::find_invalid(path) != path.size())
        return cannot("read", path, "the name is not UTF-8");
    const std::filesystem::path name = path_of(path);
    std::error_code error;
    if (!std::filesystem::exists(name, error))
        return cannot("read", path, "there is no such file");
    if (std::filesystem::is_directory(name, error))
        return cannot("read", path, "it is a folder");
    Handle file = open_to_read(name);
    if (!file)
        return cannot("read", path, last_problem());
    return file;
}

} // namespace

Result<std::string> read_file(const std::string& path) {
    QUARRY_TRY_CONST(file, open_existing(path));
    std::string content;
    static constexpr std::size_t block = std::size_t{1} << 20U;
    while (true) {
        const std::size_t begin = content.size();
        content.resize(begin + block);
        const auto count = read_some(file, std::nullopt, content.data() + begin, block);
        if (!count)
            return cannot("read", path, last_problem());
        content.resize(begin + *count);
        if (*count == 0)
            return content;
    }
}

bool file_exists(const std::string& path) {
    std::error_code error;
    return utf8::find_invalid(path) == path.size() && std::filesystem::exists(path_of(path), error);
}

Result<std::string> ByteSource::read(std::uint64_t offset, std::uint64_t count) const {
    if (offset > size() || count > size() - offset)
        return cannot("read", name(), "it is shorter than expected");
    if (count > std::numeric_limits<std::size_t>::max() / 2)
        return fail(ErrorCode::limit, std::format("a part of {} is too large for this system", name()));
    std::string bytes(static_cast<std::size_t>(count), '\0');
    QUARRY_CHECK(read_at(offset, bytes));
    return bytes;
}

Result<SourcePtr> open_file(const std::string& path) {
    QUARRY_TRY(file, open_existing(path));
    const auto size = size_of(file);
    if (!size)
        return cannot("read", path, last_problem());
    return std::make_shared<FileSource>(std::move(file), *size, path);
}

SourcePtr memory_source(std::string bytes, std::string name) {
    return std::make_shared<MemorySource>(std::move(bytes), std::move(name));
}

// ---- AtomicFile

struct AtomicFile::State {
    std::string name; // for messages
    std::filesystem::path target;
    std::filesystem::path place; // where it is until the commit
    Handle file;
    std::string waiting{}; // small pieces are written together
    bool finished = false;
    bool broken = false; // a part is missing, so it must never get its name

    [[nodiscard]] Result<void> write_out(std::string_view bytes) const;
    [[nodiscard]] Result<void> write_waiting();
    [[nodiscard]] Result<void> flush() const;
    [[nodiscard]] Result<void> rename() const;
};

namespace {

/// Takes the name for this program alone.
Result<Handle> open_to_write(const std::filesystem::path& place, const std::filesystem::path& target,
                             const std::string& name) {
#ifdef _WIN32
    static_cast<void>(target); // the folder decides who may read the file
    // Others may read it, because it is still open when it gets its name. A second
    // writer is refused, because it would have to share writing.
    Handle file(CreateFileW(place.c_str(), GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE,
                            nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file)
        return cannot("written", name, last_problem());
    return file;
#else
    // The file keeps the rights of the one that it replaces.
    struct stat before{};
    const bool replaces = ::stat(target.c_str(), &before) == 0;
    const mode_t mode = replaces ? before.st_mode & 0777U : 0666U;
    Handle file(::open(place.c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, mode));
    if (!file)
        return cannot("written", name, last_problem());
#ifndef __EMSCRIPTEN__
    if (::flock(file.get(), LOCK_EX | LOCK_NB) != 0)
        return cannot("written", name, "another program writes it now");
    // Between opening and locking, the other program could have given it its name.
    struct stat mine{};
    struct stat now{};
    if (::fstat(file.get(), &mine) != 0 || ::stat(place.c_str(), &now) != 0 || mine.st_ino != now.st_ino ||
        mine.st_dev != now.st_dev)
        return cannot("written", name, "another program writes it now");
    if (replaces && ::fchmod(file.get(), mode) != 0)
        return cannot("written", name, last_problem());
#endif
    if (::ftruncate(file.get(), 0) != 0)
        return cannot("written", name, last_problem());
    return file;
#endif
}

} // namespace

Result<void> AtomicFile::State::write_out(std::string_view bytes) const {
    while (!bytes.empty()) {
        const std::size_t count = std::min(bytes.size(), std::size_t{1} << 30U);
#ifdef _WIN32
        DWORD done = 0;
        if (WriteFile(file.get(), bytes.data(), static_cast<DWORD>(count), &done, nullptr) == 0)
            return cannot("written", name, last_problem());
#else
        const ssize_t done = ::write(file.get(), bytes.data(), count);
        if (done < 0 && errno == EINTR)
            continue;
        if (done < 0)
            return cannot("written", name, last_problem());
#endif
        bytes.remove_prefix(static_cast<std::size_t>(done));
    }
    return {};
}

Result<void> AtomicFile::State::write_waiting() {
    if (broken)
        return cannot("written", name, "a part could not be written before");
    const auto done = write_out(waiting);
    waiting.clear();
    broken = !done;
    return done;
}

Result<void> AtomicFile::State::flush() const {
#ifdef _WIN32
    const bool stored = FlushFileBuffers(file.get()) != 0;
#else
    const bool stored = ::fsync(file.get()) == 0;
#endif
    if (!stored)
        return cannot("written", name, last_problem());
    return {};
}

Result<void> AtomicFile::State::rename() const {
#ifdef _WIN32
    // Replaces the old file also while somebody still reads it.
    const std::wstring& to = target.native();
    const std::size_t bytes = sizeof(FILE_RENAME_INFO) + to.size() * sizeof(wchar_t);
    std::vector<std::max_align_t> memory(bytes / sizeof(std::max_align_t) + 1);
    auto* const request = reinterpret_cast<FILE_RENAME_INFO*>(memory.data());
    request->Flags = FILE_RENAME_FLAG_REPLACE_IF_EXISTS | FILE_RENAME_FLAG_POSIX_SEMANTICS;
    request->FileNameLength = static_cast<DWORD>(to.size() * sizeof(wchar_t));
    std::memcpy(request->FileName, to.data(), to.size() * sizeof(wchar_t));
    if (SetFileInformationByHandle(file.get(), FileRenameInfoEx, request, static_cast<DWORD>(bytes)) != 0)
        return {};
    // Not every file system knows this way.
    request->Flags = 0;
    request->ReplaceIfExists = TRUE;
    if (SetFileInformationByHandle(file.get(), FileRenameInfo, request, static_cast<DWORD>(bytes)) != 0)
        return {};
    return cannot("replaced", name, last_problem());
#else
    const std::filesystem::path folder = target.has_parent_path() ? target.parent_path() : ".";
    if (::rename(place.c_str(), target.c_str()) != 0)
        return cannot("replaced", name, last_problem());
    // From here on nothing fails, because the file has its name. That has to be stored
    // too, but not every file system can do it for a folder.
    const Handle opened(::open(folder.c_str(), O_RDONLY | O_CLOEXEC));
    if (opened)
        static_cast<void>(::fsync(opened.get()));
    return {};
#endif
}

AtomicFile::AtomicFile(std::unique_ptr<State> state) : state_(std::move(state)) {}

Result<std::unique_ptr<AtomicFile>> AtomicFile::create(const std::string& path) {
    if (utf8::find_invalid(path) != path.size())
        return cannot("written", path, "the name is not UTF-8");
    std::error_code error;
    // A link stays a link: the file behind it is replaced.
    std::filesystem::path target = std::filesystem::weakly_canonical(path_of(path), error);
    if (error)
        target = path_of(path);
    if (std::filesystem::is_directory(target, error))
        return cannot("written", path, "it is a folder");
    std::filesystem::path place = target;
    place += path_of(std::string(unfinished));
    // All memory comes first, so that no file is left if there is not enough.
    std::unique_ptr<AtomicFile> result(new AtomicFile(std::unique_ptr<State>(
        new State{path, std::move(target), std::move(place), Handle(Handle::none())})));
    State& state = *result->state_;
    QUARRY_TRY(file, open_to_write(state.place, state.target, path));
    state.file = std::move(file);
    return result;
}

AtomicFile::~AtomicFile() {
    if (state_->finished || !state_->file)
        return;
    // While it is still open, so that it is not the file of somebody else.
#ifdef _WIN32
    FILE_DISPOSITION_INFO request{TRUE};
    static_cast<void>(
        SetFileInformationByHandle(state_->file.get(), FileDispositionInfo, &request, sizeof(request)));
#else
    static_cast<void>(::unlink(state_->place.c_str()));
#endif
}

Result<void> AtomicFile::write(std::string_view bytes) {
    static constexpr std::size_t enough = std::size_t{1} << 20U;
    if (state_->waiting.size() + bytes.size() < enough) {
        state_->waiting += bytes;
        return {};
    }
    QUARRY_CHECK(state_->write_waiting());
    const auto done = state_->write_out(bytes);
    state_->broken = !done;
    return done;
}

Result<void> AtomicFile::commit() {
    QUARRY_CHECK(state_->write_waiting());
    QUARRY_CHECK(state_->flush());
    QUARRY_CHECK(state_->rename());
    state_->finished = true;
    state_->file.reset();
    return {};
}

} // namespace quarry::storage

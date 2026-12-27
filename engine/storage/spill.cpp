#include "engine/storage/spill.hpp"

#include "engine/common/workers.hpp"
#include "engine/storage/checksum.hpp"
#include "engine/storage/system_file.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <filesystem>
#include <format>
#include <mutex>
#include <optional>
#include <random>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <sddl.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace quarry::storage {

namespace {

constexpr std::string_view folder_prefix = "quarry-spill-";
constexpr std::size_t digits_of_name = 16;
constexpr std::string_view lock_name = "lock";
constexpr std::string_view file_suffix = ".spill";
/// What a lock file begins with. Without it a folder is not ours.
constexpr std::string_view lock_text = "This folder belongs to a running quarry and is removed at its end.\n";

bool is_name(std::string_view text, std::string_view characters) {
    return !text.empty() && text.find_first_not_of(characters) == std::string_view::npos;
}
bool is_folder_name(std::string_view name) {
    return name.starts_with(folder_prefix) && name.size() == folder_prefix.size() + digits_of_name &&
           is_name(name.substr(folder_prefix.size()), "0123456789abcdef");
}
bool is_file_name(std::string_view name) {
    return name.ends_with(file_suffix) &&
           is_name(name.substr(0, name.size() - file_suffix.size()), "0123456789");
}
std::string name_of(const std::filesystem::path& path) {
    const std::u8string name = path.filename().u8string();
    return {name.begin(), name.end()};
}
std::string text_of(const std::filesystem::path& path) {
    const std::u8string text = path.u8string();
    return {text.begin(), text.end()};
}

/// The folder for temporary files if the text is empty.
Result<std::filesystem::path> base_folder(const std::string& folder) {
    if (!folder.empty())
        return path_of(folder);
    std::error_code error;
    std::filesystem::path path = std::filesystem::temp_directory_path(error);
    if (error)
        return fail(ErrorCode::file, "the system has no folder for temporary files",
                    "name one with --spill-folder");
    return path;
}

#ifdef _WIN32

/// Only the owner may use the folder and what is in it.
bool make_private_folder(const std::filesystem::path& path) {
    PSECURITY_DESCRIPTOR rights = nullptr;
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;OICI;FA;;;OW)", SDDL_REVISION_1, &rights,
                                                             nullptr) == 0)
        return false;
    SECURITY_ATTRIBUTES attributes{
        .nLength = sizeof(SECURITY_ATTRIBUTES), .lpSecurityDescriptor = rights, .bInheritHandle = FALSE};
    const bool made = CreateDirectoryW(path.c_str(), &attributes) != 0;
    const DWORD problem = GetLastError();
    LocalFree(rights);
    SetLastError(problem);
    return made;
}
Handle create_file(const std::filesystem::path& path) {
    // Nobody else can open it, and it stays in the memory of the system as long as there is some.
    return Handle(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                              FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr));
}
/// Takes room on the disk for a file that grows to this size. If it fails, the next write says why.
void take_room(const Handle& file, std::uint64_t size) {
    FILE_ALLOCATION_INFO info{};
    info.AllocationSize.QuadPart = static_cast<LONGLONG>(size);
    static_cast<void>(SetFileInformationByHandle(file.get(), FileAllocationInfo, &info, sizeof info));
}
/// Opens the lock file for this program alone. While it runs, nobody else can open it.
Handle take_lock(const std::filesystem::path& path, bool is_new) {
    return Handle(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                              is_new ? CREATE_NEW : OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
}
bool is_own_folder(const std::filesystem::path& path) {
    const DWORD attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
           (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
}

#else

bool make_private_folder(const std::filesystem::path& path) { return ::mkdir(path.c_str(), 0700) == 0; }
Handle create_file(const std::filesystem::path& path) {
    Handle file(::open(path.c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
    // From here on it has no name, and the system frees it with the last handle.
    if (file)
        static_cast<void>(::unlink(path.c_str()));
    return file;
}
/// These systems choose the places on the disk only when they write to it.
void take_room(const Handle& /*file*/, std::uint64_t /*size*/) {}
/// Opens the lock file for this program alone. While it runs, nobody else gets the lock. Another program
/// that looks for old folders can have the lock of a new one for a moment, before it sees that nothing is
/// written in it. The folder is waited for then.
Handle take_lock(const std::filesystem::path& path, bool is_new) {
    const int how = is_new ? O_CREAT | O_EXCL : 0;
    Handle file(::open(path.c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW | how, 0600));
#ifndef __EMSCRIPTEN__
    int done = -1;
    do {
        done = file ? ::flock(file.get(), is_new ? LOCK_EX : LOCK_EX | LOCK_NB) : 0;
    } while (done != 0 && errno == EINTR);
    if (done != 0)
        file.reset();
#endif
    return file;
}
bool is_own_folder(const std::filesystem::path& path) {
    struct stat facts{};
    return ::lstat(path.c_str(), &facts) == 0 && S_ISDIR(facts.st_mode) && facts.st_uid == ::geteuid();
}

#endif

bool write_all(const Handle& file, std::uint64_t offset, std::string_view bytes) {
    while (!bytes.empty()) {
        const auto done = write_some(file, offset, bytes);
        if (!done)
            return false;
        offset += *done;
        bytes.remove_prefix(*done);
    }
    return true;
}

/// Removes a folder of a program that does not run any more.
bool remove_folder(const std::filesystem::path& folder) {
    if (!is_own_folder(folder))
        return false;
    const std::filesystem::path lock_path = folder / lock_name;
    Handle lock = take_lock(lock_path, false); // NOLINT(misc-const-correctness): Windows closes it below
    if (!lock)
        return false; // somebody uses it, or it has no lock and so may be anything
    std::string text(lock_text.size(), '\0');
    const auto count = read_some(lock, 0, text.data(), text.size());
    if (!count || *count != text.size() || text != lock_text)
        return false;
    std::error_code error;
    std::vector<std::filesystem::path> files;
    for (const auto& entry : std::filesystem::directory_iterator(folder, error)) {
        if (is_file_name(name_of(entry.path())) && !entry.is_directory(error))
            files.push_back(entry.path());
    }
    for (const std::filesystem::path& file : files)
        std::filesystem::remove(file, error);
    // Something of somebody else stays, and the folder with it.
    if (std::ranges::distance(std::filesystem::directory_iterator(folder, error),
                              std::filesystem::directory_iterator()) != 1)
        return false;
#ifdef _WIN32
    lock.reset(); // an open file cannot be removed
#endif
    std::filesystem::remove(lock_path, error);
    return std::filesystem::remove(folder, error);
}

/// Closes large files in a thread of its own. The system may still be writing them to the disk, and
/// closing waits for that, sometimes for a second. A query that is cancelled should not.
class Closer {
  public:
    Closer() = default;
    Closer(const Closer&) = delete;
    Closer(Closer&&) = delete;
    Closer& operator=(const Closer&) = delete;
    Closer& operator=(Closer&&) = delete;
    /// All files are gone afterwards.
    ~Closer() {
        {
            const std::scoped_lock lock(mutex_);
            stop_ = true;
        }
        wake_.notify_all();
        if (thread_.joinable())
            thread_.join();
    }

    void close(Handle file, std::uint64_t size) noexcept {
        static constexpr std::uint64_t large = std::uint64_t{1} << 20U;
        if (size < large || !Workers::has_threads())
            return;
        try {
            const std::scoped_lock lock(mutex_);
            if (!thread_.joinable())
                thread_ = std::thread([this] { serve(); });
            files_.push_back(std::move(file));
        } catch (const std::exception&) {
            // Without memory or a thread, this one waits.
            return;
        }
        wake_.notify_one();
    }

  private:
    void serve() {
        std::unique_lock lock(mutex_);
        while (true) {
            wake_.wait(lock, [this] { return stop_ || !files_.empty(); });
            if (files_.empty())
                return;
            Handle file = std::move(files_.back());
            files_.pop_back();
            lock.unlock();
            file.reset();
            lock.lock();
        }
    }

    std::mutex mutex_; // for everything below
    std::condition_variable wake_;
    bool stop_ = false;
    std::vector<Handle> files_;
    std::thread thread_;
};

class SystemSpillFile : public SpillFile {
  public:
    SystemSpillFile(Handle file, std::string name, std::shared_ptr<Closer> closer)
        : file_(std::move(file)), name_(std::move(name)), closer_(std::move(closer)) {}
    ~SystemSpillFile() override { closer_->close(std::move(file_), size()); }
    SystemSpillFile(const SystemSpillFile&) = delete;
    SystemSpillFile(SystemSpillFile&&) = delete;
    SystemSpillFile& operator=(const SystemSpillFile&) = delete;
    SystemSpillFile& operator=(SystemSpillFile&&) = delete;

  protected:
    Result<void> write_at(std::uint64_t offset, std::string_view bytes) override {
        grow(offset + bytes.size());
        if (!write_all(file_, offset, bytes))
            return cannot("written", name_, last_problem());
        return {};
    }
    Result<void> read_at(std::uint64_t offset, char* into, std::size_t count) const override {
        while (count > 0) {
            const auto done = read_some(file_, offset, into, count);
            if (!done || *done == 0)
                return cannot("read", name_, done ? "it has become shorter" : last_problem());
            offset += *done;
            into += *done;
            count -= *done;
        }
        return {};
    }

  private:
    /// If a file grows with every write, Windows sometimes stops all writes of the disk for a second.
    void grow(std::uint64_t size) {
        if (size <= room_.load(std::memory_order_relaxed))
            return;
        const std::scoped_lock lock(mutex_);
        if (size <= room_.load(std::memory_order_relaxed))
            return;
        static constexpr std::uint64_t megabyte = 1U << 20U;
        const std::uint64_t room = size + std::clamp(size, megabyte, 64 * megabyte);
        take_room(file_, room);
        room_.store(room, std::memory_order_relaxed);
    }

    Handle file_;
    std::string name_;
    std::shared_ptr<Closer> closer_;
    std::mutex mutex_; // while it grows
    std::atomic<std::uint64_t> room_ = 0;
};

class SpillFolder : public SpillFiles {
  public:
    explicit SpillFolder(std::string base) : base_(std::move(base)) {}
    ~SpillFolder() override {
        closer_.reset();
        if (path_.empty())
            return;
        std::error_code error;
#ifdef _WIN32
        lock_.reset();
#endif
        std::filesystem::remove(lock_path_, error);
        std::filesystem::remove(path_, error);
    }
    SpillFolder(const SpillFolder&) = delete;
    SpillFolder(SpillFolder&&) = delete;
    SpillFolder& operator=(const SpillFolder&) = delete;
    SpillFolder& operator=(SpillFolder&&) = delete;

    Result<std::unique_ptr<SpillFile>> create() override {
        const std::scoped_lock lock(mutex_);
        if (path_.empty())
            QUARRY_CHECK(make_folder());
        const std::filesystem::path path = path_ / std::format("{}{}", ++count_, file_suffix);
        std::string name = text_of(path);
        Handle file = create_file(path);
        if (!file)
            return cannot("written", name, last_problem());
        return std::make_unique<SystemSpillFile>(std::move(file), std::move(name), closer_);
    }

  private:
    Result<void> make_folder() {
        remove_old(base_);
        QUARRY_TRY_CONST(base, base_folder(base_));
        std::random_device random;
        static constexpr std::string_view digits = "0123456789abcdef";
        std::string name(folder_prefix);
        std::uniform_int_distribution<std::size_t> digit(0, digits.size() - 1);
        for (std::size_t index = 0; index < digits_of_name; ++index)
            name += digits[digit(random)];
        std::filesystem::path path = base / name;
        std::filesystem::path lock_path = path / lock_name;
        if (!make_private_folder(path)) {
            auto problem = cannot("created", text_of(path), last_problem());
            problem.error().hint = "name another folder with --spill-folder";
            return problem;
        }
        Handle lock = take_lock(lock_path, true);
        if (!lock || !write_all(lock, 0, lock_text)) {
            const std::string reason = last_problem();
            std::error_code error;
            lock.reset();
            std::filesystem::remove(lock_path, error);
            std::filesystem::remove(path, error);
            return cannot("written", text_of(lock_path), reason);
        }
        lock_ = std::move(lock);
        lock_path_ = std::move(lock_path);
        path_ = std::move(path);
        return {};
    }

    std::string base_;
    std::shared_ptr<Closer> closer_ = std::make_shared<Closer>();
    std::mutex mutex_; // for everything below
    std::filesystem::path path_;
    std::filesystem::path lock_path_;
    Handle lock_{Handle::none()};
    std::uint64_t count_ = 0;
};

} // namespace

Result<SpillFile::Block> SpillFile::write(std::string_view bytes) {
    const std::uint64_t offset = size_.fetch_add(bytes.size(), std::memory_order_relaxed);
    QUARRY_CHECK(write_at(offset, bytes));
    return Block{offset, bytes.size(), checksum(bytes)};
}

Result<void> SpillFile::append(Block& block, std::string_view bytes) {
    const std::uint64_t offset = size_.fetch_add(bytes.size(), std::memory_order_relaxed);
    QUARRY_CHECK(write_at(offset, bytes));
    if (block.size == 0)
        block.offset = offset;
    assert(offset == block.offset + block.size);
    block.size += bytes.size();
    block.checksum = checksum(bytes, block.checksum);
    return {};
}

Result<void> SpillFile::read(const Block& block, char* into) const {
    const auto size = static_cast<std::size_t>(block.size);
    QUARRY_CHECK(read_at(block.offset, into, size));
    if (checksum({into, size}) != block.checksum)
        return fail(ErrorCode::damaged, "a temporary file of the query does not have what was written to it");
    return {};
}

bool SpillFiles::are_possible() {
#ifdef __EMSCRIPTEN__
    return false;
#else
    return true;
#endif
}

std::shared_ptr<SpillFiles> SpillFiles::in_folder(std::string folder) {
    return std::make_shared<SpillFolder>(std::move(folder));
}

std::size_t SpillFiles::remove_old(const std::string& folder) {
    const auto base = base_folder(folder);
    if (!base)
        return 0;
    std::error_code error;
    std::vector<std::filesystem::path> found;
    for (auto entry = std::filesystem::directory_iterator(*base, error);
         !error && entry != std::filesystem::directory_iterator(); entry.increment(error)) {
        if (is_folder_name(name_of(entry->path())))
            found.push_back(entry->path());
    }
    return static_cast<std::size_t>(
        std::ranges::count_if(found, [](const std::filesystem::path& path) { return remove_folder(path); }));
}

} // namespace quarry::storage

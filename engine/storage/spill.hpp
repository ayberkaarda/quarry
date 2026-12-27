#pragma once

#include "engine/common/error.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

/// Files for rows that do not fit in memory. They live as long as one step of a query.
namespace quarry::storage {

/// Blocks of bytes, written and read by several threads at once.
class SpillFile {
  public:
    struct Block {
        std::uint64_t offset = 0;
        std::uint64_t size = 0;
        std::uint32_t checksum = 0;
    };

    SpillFile() = default;
    SpillFile(const SpillFile&) = delete;
    SpillFile(SpillFile&&) = delete;
    SpillFile& operator=(const SpillFile&) = delete;
    SpillFile& operator=(SpillFile&&) = delete;
    virtual ~SpillFile() = default;

    [[nodiscard]] Result<Block> write(std::string_view bytes);
    /// Makes a block longer, or an empty one. Nobody else may write to the file since it was begun.
    [[nodiscard]] Result<void> append(Block& block, std::string_view bytes);
    /// Fails if the bytes are not the ones that were written. `into` has room for all of them.
    [[nodiscard]] Result<void> read(const Block& block, char* into) const;
    [[nodiscard]] std::uint64_t size() const { return size_.load(std::memory_order_relaxed); }

  protected:
    [[nodiscard]] virtual Result<void> write_at(std::uint64_t offset, std::string_view bytes) = 0;
    [[nodiscard]] virtual Result<void> read_at(std::uint64_t offset, char* into, std::size_t count) const = 0;

  private:
    std::atomic<std::uint64_t> size_ = 0;
};

/// Where these files come from. For several threads. Tests have one whose files fail.
class SpillFiles {
  public:
    SpillFiles() = default;
    SpillFiles(const SpillFiles&) = delete;
    SpillFiles(SpillFiles&&) = delete;
    SpillFiles& operator=(const SpillFiles&) = delete;
    SpillFiles& operator=(SpillFiles&&) = delete;
    virtual ~SpillFiles() = default;

    [[nodiscard]] virtual Result<std::unique_ptr<SpillFile>> create() = 0;

    /// Files in a folder of their own inside of `folder`, or inside of the one that the system
    /// has for temporary files if it is empty. Only this user can read it. It is made for the
    /// first file, and removed at the end.
    ///
    /// Large files are closed by a thread of their own, a moment after the query. The system deletes
    /// each file when it is closed, also if the program crashes. What a
    /// crash leaves is the folder, and perhaps files after a power cut. The first file
    /// of the next program that uses the same `folder` removes them.
    [[nodiscard]] static std::shared_ptr<SpillFiles> in_folder(std::string folder = {});
    /// Whether this system has room for such files. The browser has not.
    [[nodiscard]] static bool are_possible();

    /// Removes what programs have left in `folder` that do not run any more. It only touches
    /// folders that have a name of ours and a lock file of ours that nobody holds, and in them
    /// only files with names of ours. Returns how many folders are gone.
    static std::size_t remove_old(const std::string& folder = {});
};

} // namespace quarry::storage

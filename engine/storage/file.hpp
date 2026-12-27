#pragma once

#include "engine/common/error.hpp"
#include "engine/common/workers.hpp"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

/// Access to files. Every path is UTF-8.
namespace quarry::storage {

/// The whole content of a file.
[[nodiscard]] Result<std::string> read_file(const std::string& path, const WorkOptions& work = {});

/// Whether something with this name exists.
[[nodiscard]] bool file_exists(const std::string& path);

/// Bytes that can be read at any place, also by several threads at once.
class ByteSource {
  public:
    ByteSource() = default;
    ByteSource(const ByteSource&) = delete;
    ByteSource(ByteSource&&) = delete;
    ByteSource& operator=(const ByteSource&) = delete;
    ByteSource& operator=(ByteSource&&) = delete;
    virtual ~ByteSource() = default;

    [[nodiscard]] virtual std::uint64_t size() const = 0;
    /// Fails if they do not all exist, before any memory is taken for them.
    [[nodiscard]] Result<std::string> read(std::uint64_t offset, std::uint64_t count) const;
    /// How messages call it.
    [[nodiscard]] virtual const std::string& name() const = 0;

  private:
    [[nodiscard]] virtual Result<void> read_at(std::uint64_t offset, std::string& into) const = 0;
};
using SourcePtr = std::shared_ptr<const ByteSource>;

/// The file stays readable as it is now, also if another one takes its name.
[[nodiscard]] Result<SourcePtr> open_file(const std::string& path);
[[nodiscard]] SourcePtr memory_source(std::string bytes, std::string name = "the file");

/// Takes bytes one after the other.
class ByteSink {
  public:
    ByteSink() = default;
    ByteSink(const ByteSink&) = delete;
    ByteSink(ByteSink&&) = delete;
    ByteSink& operator=(const ByteSink&) = delete;
    ByteSink& operator=(ByteSink&&) = delete;
    virtual ~ByteSink() = default;
    [[nodiscard]] virtual Result<void> write(std::string_view bytes) = 0;
};

/// What follows the name of a file while it is being written.
inline constexpr std::string_view unfinished = ".unfinished";

/// A file that appears under its name completely or not at all. It is written
/// next to it as NAME.unfinished. `commit` waits until the system has stored it, and
/// then gives it its name. Without a commit the other file is deleted, and one that
/// a crash has left behind is written over the next time. Only one program at a time
/// can write the same file.
class AtomicFile : public ByteSink {
  public:
    [[nodiscard]] static Result<std::unique_ptr<AtomicFile>> create(const std::string& path);
    ~AtomicFile() override;

    [[nodiscard]] Result<void> write(std::string_view bytes) override;
    /// Can still be cancelled while the system stores the last bytes. Then the old file stays. Once the
    /// file has its name, it is there for good, and this succeeds.
    [[nodiscard]] Result<void> commit(const CancelToken& cancel = {});

  private:
    struct State;
    explicit AtomicFile(std::unique_ptr<State> state);
    std::unique_ptr<State> state_;
};

} // namespace quarry::storage

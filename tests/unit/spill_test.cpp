#include "engine/storage/file.hpp"
#include "engine/storage/spill.hpp"
#include "folder.hpp"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace quarry;
using namespace quarry::storage;
using quarry::test::Folder;

namespace {

#ifndef __EMSCRIPTEN__ // it has no such files

constexpr const char* lock_text = "This folder belongs to a running quarry and is removed at its end.\n";

void write_file(const std::filesystem::path& path, const std::string& text) {
    std::ofstream(path, std::ios::binary) << text;
}

/// A folder as a program leaves it that was stopped.
std::filesystem::path leave_behind(const Folder& base, const std::string& name) {
    const std::filesystem::path path = base.file(name);
    std::filesystem::create_directory(path);
    write_file(path / "lock", lock_text);
    write_file(path / "1.spill", "rows");
    return path;
}

#endif

/// Keeps bytes in memory and changes one of them.
class WrongFile : public SpillFile {
  protected:
    Result<void> write_at(std::uint64_t /*offset*/, std::string_view bytes) override {
        bytes_ = bytes;
        return {};
    }
    Result<void> read_at(std::uint64_t offset, char* into, std::size_t count) const override {
        bytes_.copy(into, count, static_cast<std::size_t>(offset));
        into[count / 2] = static_cast<char>(into[count / 2] + 1);
        return {};
    }

  private:
    std::string bytes_;
};

} // namespace

TEST_CASE("a block that is not what was written is an error") {
    WrongFile file;
    const auto block = file.write("some rows");
    REQUIRE(block);
    std::string back(9, ' ');
    CHECK(file.read(*block, back.data()).error().code == ErrorCode::damaged);
}

#ifndef __EMSCRIPTEN__

TEST_CASE("blocks of several threads come back, and nothing is left") {
    const Folder folder("spill");
    {
        const auto files = SpillFiles::in_folder(folder.file(""));
        CHECK(folder.count() == 0); // nothing happens before the first file
        const auto file = files->create();
        REQUIRE(file);
        CHECK(folder.count() == 1);
        std::atomic<int> wrong = 0;
        std::vector<std::thread> threads;
        for (int number = 0; number < 4; ++number) {
            threads.emplace_back([&, number] {
                for (int round = 0; round < 50; ++round) {
                    const std::string text(static_cast<std::size_t>(1'000 * number + round),
                                           static_cast<char>('a' + number));
                    const auto block = (*file)->write(text);
                    std::string back(text.size(), ' ');
                    if (!block || !(*file)->read(*block, back.data()) || back != text)
                        ++wrong;
                }
            });
        }
        for (std::thread& thread : threads)
            thread.join();
        CHECK(wrong == 0);
        CHECK((*file)->size() == 4 * 50 * 49 / 2 + 1'000 * 50 * 6);
    }
    CHECK(folder.count() == 0);
}

TEST_CASE("a folder for spill files that is missing is an error") {
    const Folder folder("spill-missing");
    const auto files = SpillFiles::in_folder(folder.file("missing"));
    const auto file = files->create();
    REQUIRE_FALSE(file);
    CHECK(file.error().code == ErrorCode::file);
    CHECK(file.error().hint == "name another folder with --spill-folder");
}

TEST_CASE("the next start removes what a crash has left, and nothing else") {
    const Folder folder("spill-old");
    const auto old = leave_behind(folder, "quarry-spill-0123456789abcdef");
    // Not quite our names.
    const std::vector<std::filesystem::path> others = {
        leave_behind(folder, "quarry-spill-0123456789abcde"),
        leave_behind(folder, "quarry-spill-0123456789abcdeg"),
        leave_behind(folder, "my-quarry-spill-0123456789abcdef"),
    };
    // Our name, but somebody else has made it.
    const auto foreign = leave_behind(folder, "quarry-spill-00000000000000aa");
    write_file(foreign / "lock",
               "something else, and just as long as the text that is expected here, or more");
    const auto unlocked = leave_behind(folder, "quarry-spill-00000000000000bb");
    std::filesystem::remove(unlocked / "lock");
    // A file of somebody else stays, and its folder too.
    const auto mixed = leave_behind(folder, "quarry-spill-00000000000000cc");
    write_file(mixed / "letter.txt", "important");
    // This one runs.
    const auto files = SpillFiles::in_folder(folder.file(""));
    const auto running = files->create();
    REQUIRE(running);

    CHECK_FALSE(std::filesystem::exists(old)); // the first file has removed it
    CHECK(SpillFiles::remove_old(folder.file("")) == 0);
    for (const auto& path : others)
        CHECK(std::filesystem::exists(path / "1.spill"));
    CHECK(std::filesystem::exists(foreign / "1.spill"));
    CHECK(std::filesystem::exists(unlocked / "1.spill"));
    CHECK(std::filesystem::exists(mixed / "letter.txt"));
    CHECK((*running)->write("still there"));
    CHECK(folder.count() == 7);
    leave_behind(folder, "quarry-spill-00000000000000dd");
    CHECK(SpillFiles::remove_old(folder.file("")) == 1);
    CHECK(SpillFiles::remove_old(folder.file("missing")) == 0);
}

#ifndef _WIN32
TEST_CASE("a folder is made while others look for old ones") {
    const Folder folder("spill-race");
    std::atomic<bool> stop = false;
    std::vector<std::thread> threads;
    for (int number = 0; number < 3; ++number) {
        threads.emplace_back([&] {
            while (!stop)
                static_cast<void>(SpillFiles::remove_old(folder.file("")));
        });
    }
    int failed = 0;
    for (int round = 0; round < 400; ++round) {
        const auto files = SpillFiles::in_folder(folder.file(""));
        failed += files->create() ? 0 : 1;
    }
    stop = true;
    for (std::thread& thread : threads)
        thread.join();
    CHECK(failed == 0);
}

TEST_CASE("only the owner can read spill files") {
    const Folder folder("spill-rights");
    const auto files = SpillFiles::in_folder(folder.file(""));
    REQUIRE(files->create());
    for (const auto& entry : std::filesystem::directory_iterator(folder.file("")))
        CHECK(entry.status().permissions() == std::filesystem::perms::owner_all);
}
#endif

#endif

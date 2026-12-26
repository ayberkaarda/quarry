#include "engine/api/database.hpp"
#include "engine/common/guard.hpp"
#include "engine/storage/file.hpp"
#include "folder.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <functional>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>

#ifdef __has_feature
#if __has_feature(thread_sanitizer)
#define QUARRY_OWN_NEW // the sanitizer has its own operator new, which cannot be replaced
#endif
#endif

// Without exceptions, as in the browser, the program ends when memory is full.
#if !defined(__EMSCRIPTEN__) && !defined(QUARRY_OWN_NEW)

using namespace quarry;
using namespace quarry::test;

namespace {

/// Allocations of this thread that still work.
thread_local std::size_t allocations_left = std::numeric_limits<std::size_t>::max();

void* allocate(std::size_t size) {
    if (allocations_left == 0) {
        allocations_left = std::numeric_limits<std::size_t>::max(); // only one fails
        throw std::bad_alloc();
    }
    --allocations_left;
    if (void* const memory = std::malloc(size == 0 ? 1 : size)) // NOLINT(*-no-malloc,*-owning-memory)
        return memory;
    throw std::bad_alloc();
}

/// Runs something again and again, and each time a later allocation fails, until it
/// works. `after` looks at what is left.
template <class Function>
std::size_t fail_everywhere(Function&& run, const std::function<void()>& after) {
    std::size_t failures = 0;
    for (std::size_t allowed = 0;; ++allowed) {
        allocations_left = allowed;
        const auto done = run();
        const bool all = allocations_left != std::numeric_limits<std::size_t>::max();
        allocations_left = std::numeric_limits<std::size_t>::max();
        if (!done) {
            REQUIRE(done.error().code == ErrorCode::memory);
            ++failures;
        }
        after();
        if (all) {
            REQUIRE(done);
            return failures;
        }
    }
}

std::size_t rows_of(const Database& database, std::string_view sql) {
    const auto result = Connection(database).query(sql);
    REQUIRE(result);
    return result->rows();
}

} // namespace

// NOLINTBEGIN(*-no-malloc,*-owning-memory,misc-new-delete-overloads)
void* operator new(std::size_t size) { return allocate(size); }
void* operator new[](std::size_t size) { return allocate(size); }
void* operator new(std::size_t size, const std::nothrow_t& /*tag*/) noexcept {
    try {
        return allocate(size);
    } catch (const std::bad_alloc&) {
        return nullptr;
    }
}
void* operator new[](std::size_t size, const std::nothrow_t& tag) noexcept { return operator new(size, tag); }
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete[](void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t /*size*/) noexcept { std::free(memory); }
void operator delete[](void* memory, std::size_t /*size*/) noexcept { std::free(memory); }
// NOLINTEND(*-no-malloc,*-owning-memory,misc-new-delete-overloads)

TEST_CASE("what the standard library throws becomes an error") {
    const auto of = [](auto thrown) { return guarded([&]() -> Result<void> { throw thrown; }).error(); };
    CHECK(of(std::bad_alloc()).code == ErrorCode::memory);
    CHECK(of(std::length_error("")).code == ErrorCode::memory);
    CHECK(guarded([]() -> Result<int> { return 3; }) == 3);
}

TEST_CASE("a query without enough memory is an error at every place") {
    const Database database;
    REQUIRE(Connection(database).query(
        "CREATE TABLE t AS SELECT 1 AS x, 'a text that is too long for a string without memory' AS s "
        "UNION ALL SELECT 2, NULL"));
    const std::size_t failures = fail_everywhere(
        [&] {
            return Connection(database).query(
                "SELECT a.s || 'x', count(*), min(b.s) FROM t a JOIN t b ON a.x = b.x "
                "WHERE a.x < 5 GROUP BY 1 ORDER BY 1 LIMIT 5");
        },
        [&] { REQUIRE(rows_of(database, "SELECT * FROM t") == 2); });
    CHECK(failures > 100);
}

TEST_CASE("a table is there completely or not at all when memory is full") {
    Database database;
    bool created = false;
    const std::size_t failures = fail_everywhere(
        [&] {
            auto done = Connection(database).query("CREATE TABLE t AS SELECT 1 AS x UNION ALL SELECT 2");
            created = done.has_value();
            return done;
        },
        [&] { REQUIRE((database.catalogue().find("t") != nullptr) == created); });
    CHECK(failures > 50);
    CHECK(rows_of(database, "SELECT * FROM t") == 2);
    CHECK(fail_everywhere(
              [&] {
                  auto done = Connection(database).query("DROP TABLE t");
                  created = !done;
                  return done;
              },
              [&] { REQUIRE((database.catalogue().find("t") != nullptr) == created); }) > 5);
}

TEST_CASE("a save without enough memory leaves the old file or writes the new one") {
    const Folder folder("memory");
    const std::string path = folder.file("a.qry");
    auto database = Database::open(path);
    REQUIRE(database);
    REQUIRE(Connection(*database).query("CREATE TABLE t AS SELECT 1 AS x"));
    REQUIRE(database->save());
    REQUIRE(Connection(*database).query("CREATE TABLE u AS SELECT 2 AS x"));
    std::string before = *storage::read_file(path);
    const std::size_t failures = fail_everywhere(
        [&] { return database->save(); },
        [&] {
            REQUIRE(folder.count() == 1);
            const std::string now = *storage::read_file(path);
            const auto opened = Database::open(path);
            REQUIRE(opened);
            REQUIRE(rows_of(*opened, "SELECT * FROM t") == 1);
            // A save that has worked was reported as one, and one that has not is tried again.
            REQUIRE((now != before) == (opened->catalogue().find("u") != nullptr));
            REQUIRE(rows_of(*database, "SELECT t.x FROM t, u") == 1);
            if (now != before) {
                REQUIRE(database->catalogue().find("u")->stored); // the next access has opened it
                static_cast<void>(database->drop("u"));
                REQUIRE(database->save());
                REQUIRE(Connection(*database).query("CREATE TABLE u AS SELECT 2 AS x"));
                before = *storage::read_file(path);
            }
        });
    CHECK(failures > 50);
}

TEST_CASE("a file is opened or there is an error when memory is full") {
    const Folder folder("memory-open");
    const std::string path = folder.file("a.qry");
    {
        Database database;
        REQUIRE(Connection(database).query("CREATE TABLE t AS SELECT 1 AS x"));
        REQUIRE(database.save_as(path));
    }
    CHECK(fail_everywhere([&] { return Database::open(path); }, [] {}) > 10);
}

#endif

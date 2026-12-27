#include "engine/api/database.hpp"
#include "engine/common/guard.hpp"
#include "engine/common/workers.hpp"
#include "engine/storage/csv.hpp"
#include "engine/storage/file.hpp"
#include "folder.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <limits>
#include <new>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#ifdef __has_feature
#if __has_feature(thread_sanitizer)
#define QUARRY_OWN_NEW // the sanitizer has its own operator new, which cannot be replaced
#endif
#endif

#ifndef QUARRY_OWN_NEW

using namespace quarry;
using namespace quarry::test;

namespace {

/// Allocations of this thread that still work.
thread_local std::size_t allocations_left = std::numeric_limits<std::size_t>::max();

/// The bytes that all threads have now, and the most since the last `watch`.
std::atomic<std::int64_t> held = 0;
std::atomic<std::int64_t> most_held = 0;
/// In front of each value, for its size.
constexpr std::size_t header = std::max<std::size_t>(sizeof(std::size_t), __STDCPP_DEFAULT_NEW_ALIGNMENT__);

void* allocate(std::size_t size) {
    if (allocations_left == 0) {
        allocations_left = std::numeric_limits<std::size_t>::max(); // only one fails
        throw std::bad_alloc();
    }
    --allocations_left;
    void* const memory = std::malloc(size + header); // NOLINT(*-no-malloc,*-owning-memory)
    if (memory == nullptr)
        throw std::bad_alloc();
    *static_cast<std::size_t*>(memory) = size;
    const std::int64_t now =
        held.fetch_add(static_cast<std::int64_t>(size)) + static_cast<std::int64_t>(size);
    std::int64_t most = most_held.load();
    while (now > most && !most_held.compare_exchange_weak(most, now)) {
    }
    return static_cast<std::byte*>(memory) + header;
}

void release(void* place) noexcept {
    if (place == nullptr)
        return;
    void* const memory = static_cast<std::byte*>(place) - header;
    held.fetch_sub(static_cast<std::int64_t>(*static_cast<std::size_t*>(memory)));
    std::free(memory); // NOLINT(*-no-malloc,*-owning-memory)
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
        INFO((done ? "" : done.error().message));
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
void operator delete(void* memory) noexcept { release(memory); }
void operator delete[](void* memory) noexcept { release(memory); }
void operator delete(void* memory, std::size_t /*size*/) noexcept { release(memory); }
void operator delete[](void* memory, std::size_t /*size*/) noexcept { release(memory); }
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

TEST_CASE("the memory that is counted is what a query really has") {
    const Folder folder("held");
    const std::vector<storage::TablePtr> tables = [] {
        const Database database(Options{.threads = 4});
        REQUIRE(Connection(database).run(
            "create table digits as select 0 as n union all select 1 union all select 2 union all select 3 "
            "union all select 4 union all select 5 union all select 6 union all select 7 union all select 8 "
            "union all select 9;"
            "create table numbers as select a.n + 10 * b.n + 100 * c.n + 1000 * d.n + 10000 * e.n + 100000 * "
            "f.n "
            "as n from digits a, digits b, digits c, digits d, digits e, digits f where f.n < 2;"
            "create table t as select n as id, n * 3001 % 200000 as k, n % 1000 as g, "
            "'text ' || cast(n * 31 % 100000 as varchar) as s from numbers",
            [](const QueryResult&) {}));
        return database.catalogue().tables();
    }();
    constexpr std::int64_t megabyte = 1'048'576;
    for (const std::string_view sql : {
             "select id from (select id, k, s from t order by k limit 1 offset 199000) x",
             "select id from (select id, k, s from t order by s, k limit 1 offset 199000) x",
             "select max(n) from (select k, count(*) as n, min(s) as s from t group by k) x",
             "select max(n), max(s) from (select s, count(*) as n from t group by s) x",
             "select count(distinct k), count(distinct s) from t",
             "select count(*), max(a.s), max(b.s) from t a join t b on a.k = b.k",
             "select count(*), max(a.s), max(b.s) from t a full join t b on a.s = b.s and a.g < b.g",
             "select max(id), max(s) from (select a.id, b.s from t a join t b on a.k = b.id limit 190000) x",
         }) {
        for (const std::size_t threads : {1U, 8U}) {
            for (const std::int64_t limit : {2 * megabyte, 6 * megabyte, std::int64_t{0}}) {
                if (limit != 0 && !storage::SpillFiles::are_possible())
                    continue;
                Database database({.threads = threads,
                                   .memory_limit = static_cast<std::uint64_t>(limit),
                                   .spill_folder = folder.file(""),
                                   .worker_memory = 1'024,
                                   .trace = true});
                for (const storage::TablePtr& table : tables)
                    REQUIRE(database.create(table));
                const std::int64_t before = held.load();
                most_held = before;
                const auto result = Connection(database).query(sql);
                INFO(sql << " with " << threads << " threads and " << limit / megabyte << " MB");
                REQUIRE(result);
                const std::int64_t most = most_held.load() - before;
                std::int64_t counted = 0;
                for (const TracedStep& step : result->steps())
                    counted += step.trace.memory ? static_cast<std::int64_t>(step.trace.memory->peak) : 0;
                // Chunks on their way, the rows that a worker writes to a file, and where they are there.
                // docs/internals/execution.md says how much that is.
                const std::int64_t others = megabyte + static_cast<std::int64_t>(threads) * megabyte / 2;
                CHECK(most <= (limit == 0 ? counted : limit) + others);
            }
        }
    }
}

TEST_CASE("short rows at the begin of a CSV file do not decide how much memory the others get") {
    std::string text = "a,b,c,d,e,f\n";
    for (int row = 0; row < 40'000; ++row)
        text += "x,,,,,\n";
    for (int row = 0; row < 400; ++row)
        text += std::string(20'000, 'y') + ",,,,,\n";
    const auto shape = storage::inspect_csv(text, {});
    REQUIRE(shape);
    Workers workers(4);
    storage::CsvLoadOptions options;
    options.part_bytes = 65'536;
    options.work.workers = &workers;
    const std::int64_t before = held.load();
    most_held = before;
    const auto loaded = storage::load_csv(text, *shape, "t", options);
    REQUIRE(loaded);
    CHECK(loaded->table->rows == 40'400);
    CHECK(most_held.load() - before < 3 * static_cast<std::int64_t>(text.size()));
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

TEST_CASE("all tables are replaced or none when memory is full") {
    const auto table = [](std::string name, std::size_t rows) {
        auto made = std::make_shared<storage::Table>();
        made->name = std::move(name);
        made->rows = rows;
        return made;
    };
    const std::vector<storage::TablePtr> before = {table("a table with a long name", 1), table("another", 1)};
    const std::vector<storage::TablePtr> after = {table("a table with a long name", 2), table("another", 2),
                                                  table("a third one", 2)};
    Database database;
    const auto rows = [&] {
        std::vector<std::size_t> found;
        for (const storage::TablePtr& one : database.catalogue().tables())
            found.push_back(one->rows);
        return found;
    };
    REQUIRE(database.replace(before));
    std::size_t old = 0;
    const std::size_t failures =
        fail_everywhere([&] { return database.replace(after); },
                        [&] {
                            const bool is_old = rows() == std::vector<std::size_t>{1, 1};
                            old += is_old ? 1 : 0;
                            REQUIRE((is_old || rows() == std::vector<std::size_t>{2, 2, 2}));
                        });
    CHECK(failures > 3);
    CHECK(old == failures);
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

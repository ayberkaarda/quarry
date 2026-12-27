#include "engine/api/database.hpp"
#include "engine/common/text.hpp"
#include "engine/common/workers.hpp"
#include "engine/storage/spill.hpp"
#include "folder.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

/// The same queries with other numbers of threads, sizes of chunks and limits for the memory.
/// Faults and a cancel at every place.

using namespace quarry;
using namespace quarry::storage;
using quarry::test::Folder;

namespace {

/// Tables that every database of a test shares.
const std::vector<TablePtr>& tables() {
    static const std::vector<TablePtr> result = [] {
        const Database database(Options{.threads = 1});
        const auto made = Connection(database).run(
            "create table digits as select 0 as n union all select 1 union all select 2 union all select 3 "
            "union all select 4 union all select 5 union all select 6 union all select 7 union all select 8 "
            "union all select 9;"
            "create table numbers as select a.n + 10 * b.n + 100 * c.n + 1000 * d.n as n "
            "from digits a, digits b, digits c, digits d where d.n < 4;"
            // Keys with nulls, some without a partner on either side, and texts of all lengths.
            "create table t as select n as id, case when n % 13 = 0 then null else n * 7 % 1500 end as k, "
            "n % 37 as g, case when n % 11 = 0 then null else 'text ' || cast(n * 31 % 2000 as varchar) || "
            "case when n % 3 = 0 then ' which is much longer than most of the others' else '' end end as s, "
            "cast(n * 17 % 997 as decimal(9,2)) / 4 as d from numbers;"
            "create table u as select n as id, case when n % 17 = 0 then null else n * 3 % 2100 end as k, "
            "n % 5 as g, 'text ' || cast(n as varchar) as s from numbers where n < 2500;"
            // One value for the key of every row.
            "create table same as select n as id, 7 as k, 'the same' as s from numbers where n < 600;"
            "create table none as select n as id, n as k, 'x' as s from numbers where n < 0",
            [](const QueryResult&) {});
        REQUIRE(made);
        return database.catalogue().tables();
    }();
    return result;
}

Database with_tables(Options options) {
    Database database(std::move(options));
    for (const TablePtr& table : tables())
        REQUIRE(database.create(table));
    return database;
}

struct Case {
    std::string_view name;
    std::string_view sql;
    bool keeps_rows = true; // so many that a small limit sends them to a file
};

constexpr std::array cases = {
    Case{"inner join", "select t.id, u.id, t.s, u.s from t join u on t.k = u.k"},
    Case{"inner join with more conditions",
         "select t.id, u.id from t join u on t.k = u.k and t.id < u.id + 900 where t.g <> u.g"},
    Case{"left join", "select t.id, u.id, u.s from t left join u on t.k = u.k and u.g < 3"},
    Case{"right join", "select t.id, t.s, u.id from t right join u on t.k = u.k and t.g < 20"},
    Case{"full join", "select t.id, t.s, u.id, u.s from t full join u on t.k = u.k and t.g + u.g < 25"},
    Case{"full join on texts", "select t.id, u.id from t full join u on t.s = u.s"},
    Case{"full join with an empty table", "select t.id, x.id from t full join none x on t.k = x.k", false},
    Case{"exists", "select id, s from t where exists (select 1 from u where u.k = t.k and u.id <> t.id)"},
    Case{"not exists", "select id, s from t where not exists (select 1 from u where u.k = t.k and u.g = 1)",
         false},
    Case{"not in", "select id from t where k not in (select k from u where k is not null)"},
    Case{"not in with a null", "select id from t where k not in (select k from u)"},
    Case{"in as a value", "select id, k in (select k from u where g < 2) from t"},
    Case{"a query as a value", "select id, (select max(u.id) from u where u.k = t.k) from t"},
    Case{"a query that gives two rows", "select id, (select u.id from u where u.k = t.k) from t"},
    Case{"cross join", "select t.id, u.id from t, u where t.id < 60 and u.id < 40", false},
    Case{"join without a key",
         "select t.id, u.id from t join u on t.id < u.id where t.id < 90 and u.id < 300", false},
    Case{"join with one key for all rows",
         "select count(*), sum(a.id * b.id) from same a join same b on a.k = b.k"},
    Case{"full join with one key for all rows",
         "select a.id, b.id from same a full join same b on a.k = b.k and a.id = b.id * 2"},
    Case{"no row for one key of all rows",
         "select id from same a where not exists (select 1 from same b where a.k = b.k and a.id = b.id + 9)",
         false},
    Case{"group by a number", "select k, count(*), sum(d), min(s), max(s), avg(id) from t group by k"},
    Case{"group by a text", "select s, count(*), count(k), min(k), max(d) from t group by s"},
    Case{"group by many columns", "select g, k, s, count(*) from t group by g, k, s"},
    Case{"few groups", "select g, count(*), sum(d), min(s) from t group by g", false},
    Case{"one group", "select count(*), sum(d), min(s), max(k), avg(d) from t", false},
    Case{"different values",
         "select g, count(distinct k), sum(distinct d), count(distinct s) from t group by g"},
    Case{"different values of all rows", "select count(distinct k), count(distinct s), count(*) from t"},
    Case{"distinct", "select distinct k, s from t"},
    Case{"having", "select k from t group by k having count(*) > 2"},
    Case{"order by", "select id, k, s from t order by k desc, s, id"},
    Case{"order by with equal rows", "select g, s from t order by g"},
    Case{"order by texts", "select s, id from t order by s desc, d"},
    Case{"order by numbers with a point", "select d, id from t order by d, id desc"},
    Case{"the first of many", "select id, s from t order by d, s, id limit 20", false},
    Case{"the first after many", "select id, s from t order by d, s, id limit 900 offset 1200"},
    Case{"the first with equal rows", "select g, id from t order by g limit 50", false},
    Case{"limit", "select id, s from t where g > 3 limit 700", false},
    Case{"limit of a join", "select t.id, u.id from t join u on t.k = u.k limit 900 offset 300"},
    Case{"limit of groups", "select k, count(*) from t group by k limit 100 offset 40"},
    Case{"union all", "select k, s from t where g < 9 union all select k, s from u limit 2000 offset 500",
         false},
    Case{"everything at once",
         "select u.g, x.n, count(*), sum(t.d), count(distinct t.s) from t join u on t.k = u.k "
         "join (select k, count(*) as n from t group by k) x on x.k = u.k "
         "group by u.g, x.n order by 3 desc, 1, 2"},
};

std::string text_of(Result<QueryResult> result) {
    if (!result)
        return "error: " + result.error().message;
    std::string text = std::to_string(result->rows()) + " rows\n";
    while (const auto chunk = result->next()) {
        for (std::size_t row = 0; row < chunk->size; ++row) {
            for (const Vector& column : chunk->columns)
                text += to_text(column, row) + "|";
            text += '\n';
        }
    }
    return text;
}

std::uint64_t spilled_bytes(const QueryResult& result) {
    std::uint64_t bytes = 0;
    for (const TracedStep& step : result.steps())
        bytes += step.trace.memory ? step.trace.memory->spilled : 0;
    return bytes;
}
std::uint64_t most_memory(const QueryResult& result) {
    std::uint64_t bytes = 0;
    for (const TracedStep& step : result.steps())
        bytes = std::max(bytes, step.trace.memory ? step.trace.memory->peak : 0);
    return bytes;
}

/// Files in memory that can fail, and that count themselves.
class TestFiles : public SpillFiles {
  public:
    Result<std::unique_ptr<SpillFile>> create() override {
        if (fails())
            return fail(ErrorCode::file, "no file for a test");
        return std::make_unique<File>(*this);
    }

    /// The access with this number fails, and all after it.
    void fail_at(std::int64_t number) { left_ = number; }
    [[nodiscard]] int open() const { return open_; }
    [[nodiscard]] std::int64_t accesses() const { return accesses_; }

  private:
    class File : public SpillFile {
      public:
        explicit File(TestFiles& files) : files_(files) { ++files.open_; }
        File(const File&) = delete;
        File(File&&) = delete;
        File& operator=(const File&) = delete;
        File& operator=(File&&) = delete;
        ~File() override { --files_.open_; }

      protected:
        Result<void> write_at(std::uint64_t offset, std::string_view bytes) override {
            if (files_.fails())
                return fail(ErrorCode::file, "the disk is full in a test");
            const std::scoped_lock lock(mutex_);
            bytes_.resize(std::max(bytes_.size(), static_cast<std::size_t>(offset) + bytes.size()));
            bytes_.replace(static_cast<std::size_t>(offset), bytes.size(), bytes);
            return {};
        }
        Result<void> read_at(std::uint64_t offset, char* into, std::size_t count) const override {
            if (files_.fails())
                return fail(ErrorCode::file, "the disk is broken in a test");
            const std::scoped_lock lock(mutex_);
            bytes_.copy(into, count, static_cast<std::size_t>(offset));
            return {};
        }

      private:
        TestFiles& files_;
        mutable std::mutex mutex_;
        std::string bytes_;
    };

    bool fails() {
        ++accesses_;
        return left_.fetch_sub(1) <= 0;
    }

    std::atomic<std::int64_t> left_ = INT64_MAX;
    std::atomic<std::int64_t> accesses_ = 0;
    std::atomic<int> open_ = 0;
};

constexpr std::uint64_t kilobyte = 1'024;

} // namespace

TEST_CASE("threads, chunks and the memory never change a result") {
    struct Way {
        std::size_t threads;
        std::size_t vector_size;
        std::uint64_t memory;
    };
    std::vector<Way> ways;
    for (const std::size_t threads : {1U, 2U, 3U, 8U}) {
        for (const std::uint64_t memory : {0U, 60U, 150U, 400U, 4'000U})
            ways.push_back({threads, default_vector_size, memory * kilobyte});
        for (const std::uint64_t memory : {0U, 150U}) {
            ways.push_back({threads, 3, memory * kilobyte});
            if (threads == 1 || threads == 8)
                ways.push_back({threads, 1, memory * kilobyte});
        }
    }
    const Database plain = with_tables({.threads = 1});
    std::vector<std::string> expected;
    for (const Case& query : cases)
        expected.push_back(text_of(Connection(plain).query(query.sql)));
    for (const Way& way : ways) {
        const auto files = std::make_shared<TestFiles>();
        const Database database = with_tables({.vector_size = way.vector_size,
                                               .threads = way.threads,
                                               .memory_limit = way.memory,
                                               .spill_files = files,
                                               .morsel_rows = 100,
                                               .trace = true});
        std::size_t too_small = 0;
        for (std::size_t index = 0; index < cases.size(); ++index) {
            const Case& query = cases[index];
            INFO(query.name << " with " << way.threads << " threads, chunks of " << way.vector_size << " and "
                            << way.memory / kilobyte << " KB");
            auto result = Connection(database).query(query.sql);
            REQUIRE(files->open() == 0);
            if (!result && result.error().code == ErrorCode::memory) {
                REQUIRE(way.memory != 0);
                REQUIRE(way.memory < 150 * kilobyte);
                REQUIRE(result.error().message.contains("60 KB"));
                ++too_small;
                continue;
            }
            if (result) {
                if (way.memory == 0)
                    CHECK(spilled_bytes(*result) == 0);
                else
                    CHECK(most_memory(*result) <= way.memory);
                if (query.keeps_rows && way.memory == 60 * kilobyte)
                    CHECK(spilled_bytes(*result) > 0);
            }
            // Not CHECK, which would print all rows.
            const bool same = text_of(std::move(result)) == expected[index];
            REQUIRE(same);
        }
        CHECK(too_small < 5);
    }
}

TEST_CASE("many small runs are merged without a file") {
    // The runs are smaller than the distance between the rows that cut them into ranges.
    const Database database = with_tables({.threads = 64,
                                           .memory_limit = 16'384 * kilobyte,
                                           .spill_files = std::make_shared<TestFiles>(),
                                           .morsel_rows = 500,
                                           .worker_memory = 1,
                                           .trace = true});
    REQUIRE(
        Connection(database).query("create table many as select (a.n + 4000 * b.n) * 7919 % 200003 as k, "
                                   "a.n as x, a.n as y, b.n as z from numbers a, numbers b where b.n < 40"));
    auto result = Connection(database).query("select k, x, y, z from many order by k");
    REQUIRE(result);
    CHECK(spilled_bytes(*result) == 0);
    CHECK(result->rows() == 160'000);
    std::int32_t before = -1;
    bool sorted = true;
    while (const auto chunk = result->next()) {
        for (std::size_t row = 0; row < chunk->size; ++row) {
            const auto key = chunk->columns[0].at<std::int32_t>(row);
            sorted = sorted && key >= before;
            before = key;
        }
    }
    CHECK(sorted);
}

TEST_CASE("what one thread can do with a limit, many can do too") {
    std::size_t done = 0;
    for (const std::uint64_t limit : {4U, 14U, 50U, 150U}) {
        const auto files = std::make_shared<TestFiles>();
        const auto with = [&](std::size_t threads) {
            return with_tables({.threads = threads,
                                .memory_limit = limit * kilobyte,
                                .spill_files = files,
                                .morsel_rows = 100,
                                .worker_memory = 1});
        };
        const Database one = with(1);
        const Database few = with(6);
        const Database many = with(64);
        for (const Case& query : cases) {
            const std::string expected = text_of(Connection(one).query(query.sql));
            if (expected.starts_with("error") && expected.contains("at once"))
                continue;
            ++done;
            INFO(query.name << " with " << limit << " KB");
            for (const Database* const database : {&few, &many}) {
                const std::string text = text_of(Connection(*database).query(query.sql));
                INFO(text.substr(0, 300));
                CHECK((text == expected || text.substr(0, 200) == expected));
            }
        }
    }
    CHECK(done > 120);
}

TEST_CASE("few groups with long texts need little memory for any number of rows") {
    const Database plain = with_tables({.threads = 1});
    REQUIRE(Connection(plain).query("create table texts as select n as id, n % 3 as g, "
                                    "cast(n % 900 as varchar) || 'x' as s from numbers where n < 3000"));
    for (int time = 0; time < 9; ++time) {
        REQUIRE(Connection(plain).query("create table longer as select id, g, s || s as s from texts"));
        REQUIRE(Connection(plain).query("drop table texts"));
        REQUIRE(Connection(plain).query("create table texts as select id, g, s from longer"));
        REQUIRE(Connection(plain).query("drop table longer"));
    }
    // Up to 2 KB each. A block has one of them, and the limit has room for few.
    constexpr std::string_view sql = "select g, max(s), min(s), count(*) from texts group by g";
    const std::string expected = text_of(Connection(plain).query(sql));
    REQUIRE_FALSE(expected.starts_with("error"));
    for (const std::uint64_t limit : {24U, 32U, 48U, 100U}) {
        for (const std::size_t threads : {1U, 5U}) {
            Database database({.threads = threads,
                               .memory_limit = limit * kilobyte,
                               .spill_files = std::make_shared<TestFiles>(),
                               .morsel_rows = 10,
                               .worker_memory = 1,
                               .trace = true});
            REQUIRE(database.create(plain.catalogue().find("texts")));
            INFO(threads << " threads and " << limit << " KB");
            auto result = Connection(database).query(sql);
            REQUIRE(result);
            std::uint64_t spilled = 0;
            for (const TracedStep& step : result->steps())
                spilled += step.trace.memory ? step.trace.memory->spilled : 0;
            // Groups that have no room are put together before they are written, and not row by row, which
            // would be 12.8 MB.
            if (threads == 1 && limit == 24)
                CHECK(spilled < 10'000'000);
            const std::string text = text_of(std::move(result));
            CHECK(text.substr(0, 200) == expected.substr(0, 200));
        }
    }
}

TEST_CASE("long texts take the way through files too") {
    const Database plain = with_tables({.threads = 1});
    REQUIRE(Connection(plain).query("create table texts as select n as id, n % 7 as g, "
                                    "cast(n % 90 as varchar) || 'x' as s from numbers where n < 120"));
    for (int time = 0; time < 14; ++time) {
        REQUIRE(Connection(plain).query("create table longer as select id, g, s || s as s from texts"));
        REQUIRE(Connection(plain).query("drop table texts"));
        REQUIRE(Connection(plain).query("create table texts as select id, g, s from longer"));
        REQUIRE(Connection(plain).query("drop table longer"));
    }
    // About 45 KB each.
    for (const std::string_view sql : {
             "select id, s from texts order by s desc, id",
             "select s, count(*), max(id) from texts group by s",
             "select g, max(s), min(s) from texts group by g",
             "select a.id, b.id, b.s from texts a join texts b on a.s = b.s",
             "select a.id, b.id, a.s, b.s from texts a full join texts b on a.s = b.s and a.id < b.id",
             "select distinct s, g from texts",
             "select count(distinct s) from texts",
         }) {
        const std::string expected = text_of(Connection(plain).query(sql));
        REQUIRE_FALSE(expected.starts_with("error"));
        for (const std::uint64_t limit : {600U, 1'000U, 3'000U}) {
            for (const std::size_t threads : {1U, 5U, 32U}) {
                Database database({.threads = threads,
                                   .memory_limit = limit * kilobyte,
                                   .spill_files = std::make_shared<TestFiles>(),
                                   .morsel_rows = 10,
                                   .worker_memory = 1});
                REQUIRE(database.create(plain.catalogue().find("texts")));
                INFO(sql << " with " << threads << " threads and " << limit << " KB");
                const std::string text = text_of(Connection(database).query(sql));
                CHECK(text.substr(0, 200) == expected.substr(0, 200));
                const bool same = text == expected;
                CHECK(same);
            }
        }
    }
}

TEST_CASE("without room for files a small limit is an error that says what is missing") {
    // As in the browser.
    class NoFiles : public SpillFiles {
        Result<std::unique_ptr<SpillFile>> create() override {
            return fail(ErrorCode::memory, "this system has no files for it");
        }
    };
    const Database database = with_tables(
        {.threads = 2, .memory_limit = 60 * kilobyte, .spill_files = std::make_shared<NoFiles>()});
    for (const Case& query : cases) {
        INFO(query.name);
        const auto result = Connection(database).query(query.sql);
        if (!result)
            CHECK(
                (result.error().code == ErrorCode::memory || result.error().code == ErrorCode::cardinality));
        if (query.keeps_rows)
            CHECK_FALSE(result);
    }
}

TEST_CASE("every operator says so if the limit is too small even for files") {
    const Database database =
        with_tables({.threads = 2, .memory_limit = 200, .spill_files = std::make_shared<TestFiles>()});
    const auto message = [&](std::string_view sql) {
        const auto result = Connection(database).query(sql);
        REQUIRE_FALSE(result);
        CHECK(result.error().code == ErrorCode::memory);
        CHECK(result.error().message.contains("200 bytes"));
        CHECK_FALSE(result.error().hint.empty());
        return result.error().message;
    };
    CHECK(message("select t.id from t join u on t.k = u.k").contains("JOIN"));
    CHECK(message("select k, count(*) from t group by k").contains("GROUP BY"));
    CHECK(message("select id from t order by s").contains("ORDER BY"));
    CHECK(message("select id from t order by s limit 10").contains("ORDER BY"));
    // What keeps no rows needs none.
    CHECK(Connection(database).query("select id + 1 from t where g < 4"));
}

TEST_CASE("a join counts all that it needs at once in its error") {
    const Database made({.threads = 1});
    REQUIRE(Connection(made).run("create table a as select 1 as id, '" + std::string(100'000, 'a') +
                                     "' as s union all select 2, 'b'; create table b as select * from a",
                                 [](const QueryResult&) {}));
    // With some of these limits there is room for the longest row, but not for the table of pointers too.
    int errors = 0;
    for (std::uint64_t limit = 124'000;; limit += 20) {
        Database database(
            {.threads = 1, .memory_limit = limit, .spill_files = std::make_shared<TestFiles>()});
        for (const TablePtr& table : made.catalogue().tables())
            REQUIRE(database.create(table));
        const auto result = Connection(database).query("select a.s, b.s from a join b on a.id = b.id");
        if (result)
            break;
        ++errors;
        INFO(limit << ": " << result.error().message);
        REQUIRE(result.error().details);
        const auto need = result.error().details->memory;
        REQUIRE(need);
        CHECK(need->needed > need->available);
        CHECK(need->needed >= 100'000);
    }
    CHECK(errors > 20); // so the limits begin low enough
}

TEST_CASE("the error of a join does not count what is free again") {
    // The table of the right side is sorted, because there is no key, and only then the long left row is
    // read. Both together are never in memory.
    const Database made({.threads = 1});
    REQUIRE(Connection(made).run(
        "create table d as select 0 as n union all select 1 union all select 2 union all select 3 union all "
        "select 4 union all select 5 union all select 6 union all select 7 union all select 8 union all "
        "select 9; create table b as select 7 as k, a.n + 10 * b.n + 100 * c.n as n from d a, d b, d c;"
        "create table a as select 7 as k, '" +
            std::string(60'000, 'a') + "' as s",
        [](const QueryResult&) {}));
    std::optional<MemoryNeed> before;
    bool changed = false;
    // Not much is missing for the longest row.
    for (std::uint64_t limit = 75'000; !changed; limit += 100) {
        Database database(
            {.threads = 1, .memory_limit = limit, .spill_files = std::make_shared<TestFiles>()});
        for (const TablePtr& table : made.catalogue().tables())
            REQUIRE(database.create(table));
        const auto result =
            Connection(database).query("select b.n, length(a.s) from a left join b on a.k <= b.k");
        INFO(limit << (result ? "" : ": " + result.error().message));
        REQUIRE_FALSE(result);
        REQUIRE(result.error().details);
        const auto need = result.error().details->memory;
        REQUIRE(need);
        // Where an error goes away, there is as much as it said.
        if (before && before->needed != need->needed) {
            changed = true;
            CHECK(need->available >= before->needed);
        }
        before = need;
    }
}

TEST_CASE("a file that fails at any place gives its error and leaves nothing") {
    for (const Case& query : cases) {
        if (!query.keeps_rows)
            continue;
        INFO(query.name);
        const auto files = std::make_shared<TestFiles>();
        const Database database = with_tables(
            {.threads = 3, .memory_limit = 150 * kilobyte, .spill_files = files, .morsel_rows = 300});
        const std::string expected = text_of(Connection(database).query(query.sql));
        const std::int64_t all = files->accesses();
        if (all == 0)
            continue;
        std::mt19937_64 random(11); // NOLINT(*-msc51-cpp)
        for (int round = 0; round < 12; ++round) {
            const std::int64_t place =
                round < 3 ? round : static_cast<std::int64_t>(random() % static_cast<std::uint64_t>(all));
            files->fail_at(place);
            const std::int64_t before = files->accesses();
            const auto result = Connection(database).query(query.sql);
            CHECK(files->open() == 0);
            // Threads can need fewer accesses this time.
            if (files->accesses() - before > place) {
                REQUIRE_FALSE(result);
                if (result.error().code != ErrorCode::cardinality)
                    CHECK(result.error().code == ErrorCode::file);
            }
        }
        files->fail_at(INT64_MAX);
        const bool same = text_of(Connection(database).query(query.sql)) == expected;
        CHECK(same);
    }
}

TEST_CASE("a query can be cancelled at every place") {
    std::mt19937_64 random(12); // NOLINT(*-msc51-cpp)
    for (const std::uint64_t memory : {std::uint64_t{0}, 150 * kilobyte}) {
        for (const std::size_t threads : {1U, 4U}) {
            const auto files = std::make_shared<TestFiles>();
            const Database database = with_tables(
                {.threads = threads, .memory_limit = memory, .spill_files = files, .morsel_rows = 300});
            for (const Case& query : cases) {
                INFO(query.name << " with " << threads << " threads and " << memory / kilobyte << " KB");
                Connection connection(database);
                const CancelToken cancel;
                connection.set_cancel_token(cancel);
                cancel.cancel_after(1'000'000'000);
                const std::string expected = text_of(connection.query(query.sql));
                const std::int64_t all = 1'000'000'000 - cancel.questions_left();
                CHECK(all > 4);
                for (int round = 0; round < 25; ++round) {
                    const auto place = static_cast<std::int64_t>(random() % static_cast<std::uint64_t>(all));
                    cancel.reset();
                    cancel.cancel_after(place);
                    const auto result = connection.query(query.sql);
                    CHECK(files->open() == 0);
                    // With threads there can be fewer questions this time.
                    // And a LIMIT may have all of its rows already.
                    if (result && query.sql.contains("limit")) {
                        CHECK(result->rows() > 0);
                    } else if (cancel.questions_left() < 0) {
                        REQUIRE_FALSE(result);
                        if (result.error().code != ErrorCode::cardinality)
                            CHECK(result.error().code == ErrorCode::cancelled);
                    }
                    // Nobody goes on after the answer.
                    CHECK(cancel.late_questions() <= threads);
                }
                cancel.reset();
                const bool same = text_of(connection.query(query.sql)) == expected;
                CHECK(same);
            }
        }
    }
}

TEST_CASE("every step asks often whether it has to stop") {
    // Counted and not measured, so that a slow machine changes nothing. Each of these steps takes a
    // large part of its query.
    const Database plain = with_tables({.threads = 1, .morsel_rows = 100'000});
    const Database small = with_tables({.threads = 1,
                                        .memory_limit = 150 * kilobyte,
                                        .spill_files = std::make_shared<TestFiles>(),
                                        .morsel_rows = 100'000});
    const auto questions = [](const Database& database, std::string_view sql) {
        Connection connection(database);
        const CancelToken cancel;
        connection.set_cancel_token(cancel);
        cancel.cancel_after(1'000'000'000);
        const auto result = connection.query(sql);
        REQUIRE(result);
        return 1'000'000'000 - cancel.questions_left();
    };
    const std::int64_t nothing = questions(plain, "select id from none");
    // 360,000 pairs of rows from 600 and 600.
    CHECK(questions(plain, "select count(*) from same a join same b on a.k = b.k") > nothing + 150);
    CHECK(questions(plain, "select count(*) from same a join same b on a.k = b.k and a.id + b.id < 0") >
          nothing + 150);
    CHECK(questions(plain, "select count(*) from same a, same b where a.id + b.id < 0") > nothing + 150);
    CHECK(questions(small, "select count(*) from same a full join same b on a.k = b.k and a.id + b.id < 0") >
          nothing + 150);
    // Files are read and written in pieces.
    CHECK(questions(small, "select id, s from t order by s") >
          questions(plain, "select id, s from t order by s") + 5);
    CHECK(questions(small, "select s, count(*) from t group by s") > nothing + 60);
}

TEST_CASE("a large step asks for every part of its work") {
    // The numbers are between what the engine asks and what it would ask if a loop forgot it: matching
    // pairs, putting groups together, merging, and writing and reading each piece of a partition.
    const auto questions = [](std::uint64_t memory, std::string_view sql) {
        const Database database =
            with_tables({.threads = 1, .memory_limit = memory, .spill_files = std::make_shared<TestFiles>()});
        Connection connection(database);
        const std::string query = "with many as (select a.n + 4000 * b.n + 40000 * c.n as n, 7 as k from "
                                  "numbers a, digits b, digits c) " +
                                  std::string(sql);
        const CancelToken cancel;
        connection.set_cancel_token(cancel);
        cancel.cancel_after(1'000'000'000);
        REQUIRE(connection.query(query));
        return 1'000'000'000 - cancel.questions_left();
    };
    constexpr std::string_view key = "select count(*) from digits join many on digits.n = many.k";
    constexpr std::string_view distinct = "select count(*) from (select distinct n from many) x";
    constexpr std::string_view sort = "select n from many order by n desc";
    constexpr std::string_view full = "select count(*) from many a full join many b on a.n = b.n";
    CHECK(questions(0, key) > 300);
    CHECK(questions(0, distinct) > 850);
    CHECK(questions(0, sort) > 330);
    constexpr std::uint64_t little = 4'000'000;
    CHECK(questions(little, distinct) > 9'500);
    CHECK(questions(little, sort) > 1'100);
    CHECK(questions(little, full) > 9'500);
}

TEST_CASE("steps whose rows have no order give the same error with any number of threads") {
    const std::vector<std::string> queries = {
        "select max(cast(m as integer)) from (select k, min(s) as m from t group by k) x",
        "select max(1 / (n - 3)), max(cast(m as integer)) from (select k, count(*) as n, min(s) as m from t "
        "group by k) x",
        "select max(cast(t.s as integer)) from u left join t on u.k = t.k",
        "select max(cast(t.s as integer)) from u full join t on u.k = t.k and t.g < 3",
        "select count(*) from u where exists (select 1 from t where t.g = u.g and cast(t.s as integer) > "
        "u.id)",
        "select max((select t.id from t where t.k = u.k)) from u",
        "select id from u where exists (select 1 from t where t.g = u.g and cast(t.s as integer) > u.id)",
    };
    for (const std::string& sql : queries) {
        const std::string expected = text_of(Connection(with_tables({.threads = 1})).query(sql));
        INFO(sql);
        REQUIRE(expected.starts_with("error"));
        for (int round = 0; round < 12; ++round) {
            const Database database =
                with_tables({.threads = round < 6 ? std::size_t{3} : std::size_t{16}, .morsel_rows = 100});
            CHECK(text_of(Connection(database).query(sql)) == expected);
        }
    }
}

TEST_CASE("the plan counts what a worker did before an error that a LIMIT does not need") {
    const Database database({.vector_size = 100, .threads = 4, .morsel_rows = 100, .document = true});
    Connection connection(database);
    // 100 rows of the first morsel are wanted and 50 of the fourth, and the fifth one has the error.
    REQUIRE(
        connection.run("create table t as select d.n * 100 + e.n * 10 + f.n as n from "
                       "(select 0 as n union all select 1 union all select 2 union all select 3 union all "
                       "select 4 union all select 5) d, "
                       "(select 0 as n union all select 1 union all select 2 union all select 3 union all "
                       "select 4 union all select 5 union all select 6 union all select 7 union all "
                       "select 8 union all select 9) e, "
                       "(select 0 as n union all select 1 union all select 2 union all select 3 union all "
                       "select 4 union all select 5 union all select 6 union all select 7 union all "
                       "select 8 union all select 9) f order by n",
                       [](const QueryResult&) {}));
    // The fourth morsel takes long, so the error is there before the LIMIT has its rows.
    std::string slow;
    for (int step = 0; step < 90; ++step)
        slow += "abs(";
    slow += "n" + std::string(90, ')');
    const std::string sql = "select n + 0 from t where (n < 100 or n >= 300) and "
                            "case when n between 300 and 399 then " +
                            slow + " >= 0 else true end and 10 / (n - 400) < 1 limit 150";
    // A number in the document after some text.
    const auto number_after = [](std::string_view document, std::string_view step, std::string_view key) {
        const std::size_t begin = document.find(key, document.find(step));
        REQUIRE(begin != std::string_view::npos);
        std::uint64_t number = 0;
        const char* const first = document.data() + begin + key.size();
        REQUIRE(std::from_chars(first, document.data() + document.size(), number).ec == std::errc());
        return number;
    };
    int errors = 0;
    for (int round = 0; round < 300; ++round) {
        const auto result = connection.query(sql);
        INFO((result ? "" : result.error().message));
        REQUIRE(result);
        REQUIRE(result->rows() == 150);
        const std::string document = result->document().value_or("");
        INFO(round);
        // The rows that the filter gave, or more if a morsel after them was at an end.
        CHECK(number_after(document, "\"operation\":\"filter\"", "\"actual\":{\"rows\":") >= 150);
        CHECK(number_after(document, "\"operation\":\"project\"", "\"leftOut\":") <= 600);
        // Only an error can stop the filter if the scan has given all rows.
        const auto ending = [&](std::string_view step) {
            const std::string_view key = "\"ending\":\"";
            const std::size_t begin = document.find(key, document.find(step));
            REQUIRE(begin != std::string::npos);
            return std::string_view(document).substr(begin + key.size(), 8);
        };
        if (ending("\"operation\":\"filter\"") == "stopped\"" &&
            ending("\"operation\":\"scan\"") == "complete")
            ++errors;
    }
    INFO(errors << " rounds had the error");
    // With one thread, as in the browser, nobody works on a morsel that is not needed.
    CHECK((errors > 0) == Workers::has_threads());
}

TEST_CASE("an error of rows without an order is looked for once more") {
    // With one thread the first run always ends with the same error. The rows are chosen so that it is
    // another one than with an order, which only the second run finds.
    const Database database = with_tables({.threads = 1});
    REQUIRE(Connection(database).run(
        "create table bad as select 'x' || cast(n as varchar) as s, n as k from numbers;"
        "create table few as select s, k from bad where k < 300;"
        "create table good as select n % 50 as k from numbers;"
        "create table some as select n as i, n % 50 as k, "
        "case when n = 0 then '0' else 'x' || cast(n as varchar) end as s "
        "from numbers where n < 300",
        [](const QueryResult&) {}));
    struct Pair {
        std::string_view name;
        std::string_view sql;     // the failing rows have no order here
        std::string_view ordered; // but here, because they are the result
    };
    for (const auto& [name, sql, ordered] : {
             Pair{"groups",
                  "select max(cast(m as integer)) from (select s, min(s) as m from bad group by s) x",
                  "select cast(m as integer) from (select s, min(s) as m from bad group by s) x"},
             Pair{"right rows without a partner",
                  "select max(case when n.n is null then cast(few.s as integer) end) from numbers n full "
                  "join few "
                  "on n.n + 100 = few.k",
                  "select case when n.n is null then cast(few.s as integer) end from numbers n full join few "
                  "on n.n + 100 = few.k"},
             // Without an order all left rows meet their first partner before one meets its second.
             Pair{"pairs", "select max(cast(some.s as integer)) from some join good on some.k = good.k",
                  "select cast(some.s as integer) from some join good on some.k = good.k"},
             Pair{"keys of the right side of EXISTS",
                  "select i from some where exists (select 1 from (select distinct s from bad) z where "
                  "cast(z.s as "
                  "integer) = some.i)",
                  "select cast(s as integer) from (select distinct s from bad) z"},
             Pair{"keys of the right side of NOT EXISTS below an aggregate",
                  "select count(*) from some where not exists (select 1 from (select distinct s from bad) z "
                  "where "
                  "cast(z.s as integer) = some.i)",
                  "select cast(s as integer) from (select distinct s from bad) z"},
             Pair{"keys of the right side of a mark",
                  "select i, exists (select 1 from (select distinct s from bad) z where cast(z.s as integer) "
                  "= "
                  "some.i) as m from some",
                  "select cast(s as integer) from (select distinct s from bad) z"},
         }) {
        INFO(name);
        const std::string expected = text_of(Connection(database).query(ordered));
        REQUIRE(expected.starts_with("error"));
        CHECK(text_of(Connection(database).query(sql)) == expected);
    }
}

TEST_CASE("the first error is the one of the query") {
    // The row with it is the last one of its part, and the next part begins with another one.
    const Database database = with_tables({.vector_size = 1, .threads = 4, .morsel_rows = 100});
    for (int round = 0; round < 300; ++round) {
        const auto result = Connection(database).query(
            "select cast(case n when 1099 then 'first' when 1100 then 'second' else '1' end as integer) "
            "from numbers");
        REQUIRE_FALSE(result);
        REQUIRE(result.error().message.contains("first"));
    }
}

#ifndef __EMSCRIPTEN__ // it has no threads and no folder for these

TEST_CASE("a cancel from another thread stops a long query") {
    const Database database = with_tables({.threads = 4});
    Connection connection(database);
    const CancelToken cancel;
    connection.set_cancel_token(cancel);
    std::atomic<bool> runs = false;
    std::thread other([&] {
        while (!runs)
            std::this_thread::yield();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        cancel.cancel();
    });
    runs = true;
    // 64 billion pairs of rows, which would take minutes.
    const auto result =
        connection.query("select count(*) from numbers a, numbers b, numbers c where a.n + b.n + c.n < 0");
    other.join();
    REQUIRE_FALSE(result);
    CHECK(result.error().code == ErrorCode::cancelled);
    CHECK(text_of(connection.query("select 1")).starts_with("error"));
    cancel.reset();
    CHECK(text_of(connection.query("select 1")) == "1 rows\n1|\n");
}

/// How often a statement asks whether it has to stop.
std::int64_t questions_of(const Database& database, std::string_view sql) {
    static constexpr std::int64_t many = 1'000'000'000;
    Connection connection(database);
    const CancelToken token;
    token.cancel_after(many);
    connection.set_cancel_token(token);
    const auto done = connection.query(sql);
    INFO((done ? "" : done.error().message));
    REQUIRE(done);
    return many - token.questions_left();
}

/// Rows with different texts, with 10 MB or more in every operator that keeps them.
void make_wide(const Database& database) {
    REQUIRE(Connection(database).query("create table wide as select a.n * 40 + b.n as n, 7 as k, "
                                       "'a text of this row: ' || cast(a.n * 40 + b.n as varchar) as s "
                                       "from numbers a, numbers b where b.n < 40"));
}

TEST_CASE("whoever cancels does not wait until the memory is free") {
    const Folder folder("give-up");
    const Database database = with_tables({.threads = 1, .trace = true});
    make_wide(database);
    {
        std::ofstream file(folder.file("wide.csv"), std::ios::binary);
        for (int row = 0; row < 160'000; ++row)
            file << row << ",a text of this row that is not short: " << row << '\n';
    }
    REQUIRE(Connection(database).query("create table loaded (n integer, s varchar)"));
    struct Step {
        std::string name;
        std::string sql;
        std::uint64_t bytes = 0; // or 0 if the trace knows them
    };
    const std::vector<Step> steps = {
        {"join", "select count(*) from wide a join wide b on a.n = b.n and a.s = b.s"},
        {"join with one key",
         "select count(*) from (select * from wide where n < 3) a left join wide b on a.k = b.k"},
        {"full join", "select count(*) from wide a full join wide b on a.n = b.n + 3 and a.s < b.s"},
        {"group by", "select count(*) from (select s, count(*) as c from wide group by s) x"},
        {"distinct", "select k, count(distinct s) from wide group by k"},
        {"order by", "select count(*) from (select n, s from wide order by s limit 159999) x"},
        {"create table", "create table other as select n, s from wide", 2'500'000},
        {"copy", "copy loaded from '" + folder.file("wide.csv") + "' (header false)", 6'000'000},
    };
    const Workers& workers = database.workers();
    for (const auto& [name, sql, bytes] : steps) {
        INFO(name);
        std::uint64_t held = bytes;
        if (held == 0) {
            const auto usual = Connection(database).query(sql);
            REQUIRE(usual);
            held = most_memory(*usual);
            REQUIRE(held > 5'000'000);
        }
        // What works, frees its memory itself.
        const std::int64_t questions = questions_of(database, sql);
        REQUIRE(workers.wait_for_discarded({}));
        REQUIRE(Connection(database).query("drop table if exists other"));
        std::uint64_t most = 0;
        for (int part = 1; part < 20; ++part) {
            Connection connection(database);
            const CancelToken token;
            token.cancel_after(questions * part / 20);
            connection.set_cancel_token(token);
            database.workers().hold_discarded(true);
            const auto done = connection.query(sql);
            REQUIRE(!done);
            REQUIRE(done.error().code == ErrorCode::cancelled);
            // Nothing is freed now, so this is what would have taken the time.
            most = std::max(most, workers.discarded_bytes());
            database.workers().hold_discarded(false);
            REQUIRE(workers.wait_for_discarded({}));
            REQUIRE(workers.discarded_bytes() == 0);
        }
        CHECK(most >= held / 4 * 3);
    }
}

TEST_CASE("the next query waits until the memory of a cancelled one is free") {
    for (const std::size_t threads : {std::size_t{1}, std::size_t{4}}) {
        const Database database = with_tables({.threads = threads, .memory_limit = 64'000'000});
        make_wide(database);
        const std::string sql = "select count(*) from (select s, count(*) as c from wide group by s) x";
        const std::string fails = "select 1 / (c - 1) from (select s, count(*) as c from wide group by s) x";
        const auto stop = [&](const std::string& query, std::int64_t questions) {
            Connection connection(database);
            const CancelToken token;
            token.cancel_after(questions);
            connection.set_cancel_token(token);
            return connection.query(query);
        };
        const std::int64_t questions = questions_of(database, sql);
        for (const bool by_error : {false, true}) {
            database.workers().hold_discarded(true);
            const auto stopped = by_error ? Connection(database).query(fails) : stop(sql, questions / 2);
            REQUIRE(!stopped);
            CHECK((stopped.error().code == ErrorCode::cancelled) != by_error);
            CHECK(database.workers().discarded_bytes() > 3'000'000);
            // Whoever keeps no rows needs none of it.
            CHECK(text_of(Connection(database).query("select id from none")) == "0 rows\n");
            // Waiting can be cancelled too.
            Connection waiting(database);
            const CancelToken token;
            waiting.set_cancel_token(token);
            std::atomic<bool> over = false;
            std::thread other([&] {
                const auto result = waiting.query(sql);
                over = true;
                if (result || result.error().code != ErrorCode::cancelled)
                    over = false;
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            CHECK_FALSE(over);
            token.cancel();
            other.join();
            CHECK(over);
            // And it goes on by itself.
            std::string text;
            over = false;
            std::thread next([&] {
                text = text_of(Connection(database).query(sql));
                over = true;
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            CHECK_FALSE(over);
            database.workers().hold_discarded(false);
            next.join();
            CHECK(text == "1 rows\n160000|\n");
            CHECK(database.workers().discarded_bytes() == 0);
        }
        // The database takes with it what is not free yet.
        database.workers().hold_discarded(true);
        CHECK(!stop(sql, questions / 2));
    }
}

TEST_CASE("the second run waits until the memory of the first one is free") {
    const Database database = with_tables({.threads = 4, .memory_limit = 64'000'000});
    make_wide(database);
    database.workers().hold_discarded(true);
    std::atomic<bool> over = false;
    std::string text;
    std::thread query([&] {
        text = text_of(Connection(database).query(
            "select max(1 / (c - 1)) from (select s, count(*) as c from wide group by s) x"));
        over = true;
    });
    // The first run has failed when it has left its memory to the workers.
    while (database.workers().discarded_bytes() < 3'000'000 && !over)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    CHECK_FALSE(over);
    database.workers().hold_discarded(false);
    query.join();
    CHECK(text.starts_with("error"));
}

// It depends on the machine and on what else runs there, so it is only run by name:
// unit_tests "[clock]"
TEST_CASE("how long a cancel takes", "[.clock]") {
    const Folder folder("clock");
    const Database database(Options{.threads = 8, .spill_folder = folder.file("")});
    Database small(Options{.threads = 8, .memory_limit = 64'000'000, .spill_folder = folder.file("")});
    const auto made = Connection(database).run(
        "create table d as select 0 as n union all select 1 union all select 2 union all select 3 union all "
        "select 4 union all select 5 union all select 6 union all select 7 union all select 8 union all "
        "select 9; create table big as select x.n + 1000 * y.n as n, x.n % 7 as g, 7 as k, "
        "'text number ' || cast((x.n + 1000 * y.n) * cast(7919 as bigint) % 6000011 as varchar) as s from "
        "(select a.n + 10 * b.n + 100 * c.n as n from d a, d b, d c) x, "
        "(select a.n + 10 * b.n + 100 * c.n + 1000 * e.n as n from d a, d b, d c, d e where e.n < 6) y; "
        "create table large as select n, s from big union all select n + 6000000, s || ' of the second part' "
        "from big union all select n + 12000000, s || ' of the third part' from big",
        [](const QueryResult&) {});
    INFO((made ? "" : made.error().message));
    REQUIRE(made);
    for (const TablePtr& table : database.catalogue().tables())
        REQUIRE(small.create(table));
    std::string csv = "n,s\n";
    for (int row = 0; row < 6'000'000; ++row)
        csv += std::to_string(row) + ",\"text, " + std::to_string(row % 1000) + "\"\n";
    std::ofstream(folder.file("big.csv"), std::ios::binary) << csv;
    std::string joins = "select count(*) from ";
    std::string keys = " where ";
    for (int table = 0; table < 12; ++table) {
        joins += (table == 0 ? "d t" : ", d t") + std::to_string(table);
        for (int other = 0; other < table; ++other)
            keys += (table == 1 ? "t" : " and t") + std::to_string(table) + ".n = t" + std::to_string(other) +
                    ".n";
    }
    const std::vector<std::pair<std::string, std::string>> steps = {
        {"filter", "select count(*) from big where s like '%99%7%1%'"},
        {"join", "select count(*) from big a join big b on a.n = b.n"},
        {"join with one key", "select count(*) from big a join big b on a.k = b.k"},
        {"join without a key", "select count(*) from big a, big b where a.n + b.n < 0"},
        {"full join", "select count(*) from big a full join big b on a.n = b.n + 3000000"},
        {"group by", "select count(*) from (select s, count(*) as c, min(n) as m from big group by s) x"},
        {"distinct", "select g, count(distinct s) from big group by g"},
        {"order by", "select count(*) from (select n, s from big order by s, n limit 5999999) x"},
        {"order by with a limit", "select n, s from big order by s, n limit 100"},
        {"copy", "copy loaded from '" + folder.file("big.csv") + "' (header, delimiter ',')"},
        {"create table", "create table other as select n, s from big"},
        {"order of joins", joins + keys},
        {"large join", "select count(*) from large a join large b on a.n = b.n and a.s = b.s"},
        {"large full join", "select count(*) from large a full join large b on a.n = b.n + 3 and a.s < b.s"},
        {"large group by",
         "select count(*) from (select s, count(*) as c, min(n) as m from large group by s) x"},
        {"large order by", "select count(*) from (select n, s from large order by s, n limit 17999999) x"},
        {"large create table", "create table other as select n, s from large"},
        {"large error", "select count(*) from (select s, sum(1 / (n - 17999999)) from large group by s) x"},
    };
    std::mt19937_64 random(13); // NOLINT(*-msc51-cpp)
    using Clock = std::chrono::steady_clock;
    using Milliseconds = std::chrono::duration<double, std::milli>;
    for (const Database* const where : {&database, &std::as_const(small)}) {
        for (const auto& [name, sql] : steps) {
            double worst = 0;
            int stopped = 0;
            double usual = 0;
            std::uint64_t most_left = 0;
            double freed = 0;
            for (int round = 0; round < 21; ++round) {
                Connection connection(*where);
                const auto ignore = [](const QueryResult&) {};
                REQUIRE(connection.run("drop table if exists other; drop table if exists loaded; "
                                       "create table loaded (n integer, s varchar)",
                                       ignore));
                const CancelToken cancel;
                connection.set_cancel_token(cancel);
                // The first round finds out how long it takes, but not more than two seconds.
                const double wait =
                    round == 0 ? 2'000 : usual * static_cast<double>(random() % 1'000) / 1'000;
                std::atomic<bool> over = false;
                Clock::time_point pressed;
                std::thread other([&] {
                    const auto until = Clock::now() + Milliseconds(wait);
                    while (Clock::now() < until && !over)
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    pressed = Clock::now();
                    cancel.cancel();
                });
                const auto begin = Clock::now();
                const auto done = connection.run(sql, ignore);
                const auto end = Clock::now();
                most_left = std::max(most_left, where->workers().discarded_bytes());
                REQUIRE(where->workers().wait_for_discarded({}));
                freed = std::max(freed, Milliseconds(Clock::now() - end).count());
                over = true;
                other.join();
                if (round == 0) {
                    usual = std::min(Milliseconds(end - begin).count(), 2'000.0);
                } else if (!done) {
                    ++stopped;
                    worst = std::max(worst, Milliseconds(end - pressed).count());
                }
            }
            WARN((where == &small ? "with 64 MB, " : "")
                 << name << ": " << usual << " ms, stopped " << stopped << " times, at most after " << worst
                 << " ms, then " << most_left / 1'000'000 << " MB were free after " << freed << " ms");
            // Without a cancel in time nothing was measured.
            CHECK(stopped >= 5);
            CHECK(worst <= 100);
        }
    }
}

TEST_CASE("nothing is left in the folder for files") {
    const Folder folder("parallel");
    {
        const Database database =
            with_tables({.threads = 4, .memory_limit = 150 * kilobyte, .spill_folder = folder.file("")});
        Connection connection(database);
        const CancelToken cancel;
        connection.set_cancel_token(cancel);
        const std::string_view sql = "select t.s, u.s from t full join u on t.k = u.k order by 1, 2";
        const std::string expected = text_of(Connection(with_tables({.threads = 1})).query(sql));
        CHECK(expected == text_of(connection.query(sql)));
        CHECK(folder.count() == 1); // the folder of this database, without a file
        cancel.cancel_after(120);
        CHECK_FALSE(connection.query(sql));
        // A query that is given up is taken apart in the background, and another thread closes its large
        // files, so that no cancel waits for the disk. They are gone a moment later.
        const auto files_left = [&] {
            std::size_t files = 0;
            for (const auto& entry : std::filesystem::directory_iterator(folder.file(""))) {
                for (const auto& file : std::filesystem::directory_iterator(entry.path()))
                    files += file.path().filename() == "lock" ? 0U : 1U;
            }
            return files;
        };
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (files_left() != 0 && std::chrono::steady_clock::now() < until)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        CHECK(files_left() == 0);
    }
    CHECK(folder.count() == 0);
}

TEST_CASE("several connections run queries at the same time") {
    const Database database = with_tables({.threads = 4, .memory_limit = 400 * kilobyte});
    std::vector<std::string> expected;
    for (const Case& query : cases)
        expected.push_back(text_of(Connection(database).query(query.sql)));
    std::atomic<int> wrong = 0;
    std::vector<std::thread> threads;
    for (std::size_t number = 0; number < 4; ++number) {
        threads.emplace_back([&, number] {
            for (std::size_t index = number; index < cases.size(); index += 2)
                wrong += text_of(Connection(database).query(cases[index].sql)) == expected[index] ? 0 : 1;
        });
    }
    for (std::thread& thread : threads)
        thread.join();
    CHECK(wrong == 0);
}

#endif

#include "engine/api/database.hpp"
#include "engine/api/storage_report.hpp"
#include "engine/common/text.hpp"
#include "engine/storage/file.hpp"
#include "engine/storage/table_file.hpp"
#include "folder.hpp"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <vector>

#ifdef __linux__
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace quarry;
using namespace quarry::test;

namespace {

std::string answer(const Database& database, std::string_view sql) {
    auto result = Connection(database).query(sql);
    if (!result)
        return "error: " + result.error().message;
    std::string text = result->message();
    while (const auto chunk = result->next()) {
        for (std::size_t row = 0; row < chunk->size; ++row) {
            for (const Vector& column : chunk->columns)
                text += to_text(column, row) + "|";
        }
    }
    return text;
}

Database open(const std::string& path) {
    auto database = Database::open(path);
    INFO((database ? "" : database.error().message));
    REQUIRE(database);
    return *database;
}

} // namespace

TEST_CASE("tables are there again after a file was closed") {
    const Folder folder("again");
    const std::string path = folder.file("music.qry");
    {
        Database database = open(path);
        CHECK(!storage::file_exists(path));
        REQUIRE(database.save()); // nothing has changed, so there is no file
        CHECK(!storage::file_exists(path));
        CHECK(answer(database, "CREATE TABLE t AS SELECT 1 AS x, 'a' AS s UNION ALL SELECT NULL, 'b'") ==
              "table t created with 2 rows");
        REQUIRE(database.save());
        CHECK(database.catalogue().find("t")->stored);
        CHECK(answer(database, "SELECT x, s FROM t") == "1|a|NULL|b|");
        CHECK(answer(database, "CREATE TABLE empty (y DOUBLE)") == "table empty created");
        REQUIRE(database.save());
    }
    Database database = open(path);
    CHECK(answer(database, "SELECT x, s FROM t") == "1|a|NULL|b|");
    CHECK(answer(database, "SELECT count(y) FROM empty") == "0|");
    CHECK(database.catalogue().find("T")->statistics->columns[0].nulls == 1);
    const auto bytes = storage::read_file(path);
    REQUIRE(database.save());
    CHECK(storage::read_file(path) == bytes);

    CHECK(answer(database, "DROP TABLE t") == "table t dropped");
    REQUIRE(database.save());
    CHECK(answer(open(path), "SELECT x FROM t").starts_with("error"));
    CHECK(folder.count() == 1);
}

TEST_CASE("rows are added to a table from a file") {
    const Folder folder("append");
    const std::string path = folder.file("music.qry");
    Database database = open(path);
    REQUIRE(Connection(database).query("CREATE TABLE t AS SELECT 1 AS x, 'a' AS s"));
    REQUIRE(database.save());
    storage::Table more;
    more.name = "t";
    more.columns = database.catalogue().find("t")->columns;
    more.rows = 1;
    const auto x = std::make_shared<Column>(more.columns[0].type);
    const auto s = std::make_shared<Column>(more.columns[1].type);
    x->append_value(std::int32_t{2});
    s->append_value(std::string_view("b"));
    more.data = {x, s};
    REQUIRE(database.append(more));
    CHECK(answer(database, "SELECT x, s FROM t") == "1|a|2|b|");
    REQUIRE(database.save());
    CHECK(answer(open(path), "SELECT x, s FROM t") == "1|a|2|b|");
}

TEST_CASE("changes of somebody else are not written over") {
    const Folder folder("both");
    const std::string path = folder.file("music.qry");
    Database first = open(path);
    Database second = open(path);
    REQUIRE(Connection(first).query("CREATE TABLE a AS SELECT 1 AS x"));
    REQUIRE(Connection(second).query("CREATE TABLE b AS SELECT 2 AS x"));
    REQUIRE(first.save());
    const auto saved = second.save();
    REQUIRE(!saved);
    CHECK(saved.error().message.ends_with("exists already"));
    CHECK(answer(second, "SELECT x FROM b") == "2|"); // still in memory
    REQUIRE(second.save_as(folder.file("other.qry")));

    Database third = open(path);
    REQUIRE(Connection(first).query("CREATE TABLE c AS SELECT 3 AS x"));
    REQUIRE(first.save());
    REQUIRE(Connection(third).query("DROP TABLE a"));
    CHECK(third.save().error().message.ends_with("was changed by another program"));
    CHECK(answer(open(path), "SELECT a.x + c.x FROM a, c") == "4|");
    CHECK(folder.count() == 2);
}

#ifdef __linux__
TEST_CASE("a save that has worked is one, also if the new file cannot be opened") {
    if (geteuid() == 0)
        SKIP("this user may open every file");
    const Folder folder("reopen");
    const std::string path = folder.file("music.qry");
    Database database;
    REQUIRE(Connection(database).query("CREATE TABLE t AS SELECT 1 AS x"));
    REQUIRE(Connection(database).query("CREATE TABLE u AS SELECT 2 AS x"));
    const mode_t before = umask(0777); // nobody may read the new file
    const auto saved = database.save_as(path);
    umask(before);
    REQUIRE(saved);
    CHECK(database.path() == path);
    CHECK(!storage::open_file(path));
    // The rows are still in memory, and there is nothing left to save.
    CHECK(answer(database, "SELECT t.x + u.x FROM t, u") == "3|");
    CHECK(!database.catalogue().find("t")->stored);
    CHECK(database.save());
    CHECK(answer(database, "DROP TABLE u") == "table u dropped");
    CHECK(answer(database, "CREATE TABLE u AS SELECT 5 AS x") == "table u created with 1 rows");

    std::filesystem::permissions(path, std::filesystem::perms::owner_all);
    CHECK(database.catalogue().find("t")->stored);  // the next access has opened it
    CHECK(!database.catalogue().find("u")->stored); // but this one is new
    CHECK(answer(database, "SELECT t.x + u.x FROM t, u") == "6|");
    REQUIRE(database.save()); // it knows that the file is its own
    CHECK(answer(open(path), "SELECT t.x + u.x FROM t, u") == "6|");
}

TEST_CASE("a file that somebody else has written is not taken for the own one") {
    if (geteuid() == 0)
        SKIP("this user may open every file");
    const Folder folder("other");
    const std::string path = folder.file("music.qry");
    Database database;
    REQUIRE(Connection(database).query("CREATE TABLE t AS SELECT 1 AS x"));
    const mode_t before = umask(0777);
    const auto saved = database.save_as(path);
    umask(before);
    REQUIRE(saved);
    std::filesystem::remove(path);
    Database other = open(path);
    REQUIRE(Connection(other).query("CREATE TABLE t AS SELECT 9 AS x"));
    REQUIRE(other.save());
    CHECK(answer(database, "SELECT x FROM t") == "1|");
    CHECK(answer(database, "CREATE TABLE u AS SELECT 5 AS x") == "table u created with 1 rows");
    CHECK(database.save().error().message.ends_with("was changed by another program"));
}
#endif

TEST_CASE("equal texts of a small file do not fill the memory") {
    const Folder folder("texts");
    const std::string path = folder.file("texts.qry");
    static constexpr std::size_t rows = 100'000;
    storage::Table table;
    table.name = "t";
    table.columns = {{"same", Type{TypeId::varchar}}, {"few", Type{TypeId::varchar}}};
    table.rows = rows;
    const auto same = std::make_shared<Column>(table.columns[0].type);
    const auto few = std::make_shared<Column>(table.columns[1].type);
    const std::string text(1'000, 'a');
    const std::vector<std::string> texts = {text + "1", text + "2", text + "3"};
    for (std::size_t row = 0; row < rows; ++row) {
        same->append_value(std::string_view(text));
        few->append_value(std::string_view(texts[row * row % 7 % 3]));
    }
    table.data = {same, few};
    REQUIRE(storage::collect_statistics(table));
    Database database;
    const auto shared = std::make_shared<const storage::Table>(std::move(table));
    REQUIRE(database.create(shared));
    REQUIRE(database.save_as(path));
    REQUIRE(Connection(database).query("CREATE TABLE copy AS SELECT * FROM t ORDER BY few"));
    const storage::TablePtr copy = database.catalogue().find("copy");
    for (const auto& column : copy->data) {
        std::set<const char*> places;
        for (const std::string_view value : column->values<std::string_view>())
            places.insert(value.data());
        CHECK(places.size() <= 3);
    }
}

TEST_CASE("a save can be cancelled at every place, and the old file stays whole") {
    const Folder folder("cancel-save");
    const std::string path = folder.file("music.qry");
    Database database = open(path);
    // One table that is copied from the old file, and a new one with several row groups.
    REQUIRE(Connection(database).query("CREATE TABLE digits AS SELECT 0 AS n UNION ALL SELECT 1 UNION ALL "
                                       "SELECT 2 UNION ALL SELECT 3 UNION ALL SELECT 4 UNION ALL SELECT 5 "
                                       "UNION ALL SELECT 6 UNION ALL SELECT 7 UNION ALL SELECT 8"));
    REQUIRE(database.save());
    const auto before = storage::read_file(path);
    REQUIRE(Connection(database).query("CREATE TABLE t AS SELECT a.n + 9 * b.n AS x, 'text' AS s FROM "
                                       "digits a, digits b, digits c, digits d, digits e, digits f"));
    const std::string rows = answer(database, "SELECT count(*), sum(x) FROM t");
    std::int64_t places = 0;
    for (const bool new_file : {true, false}) {
        const std::string other = folder.file("other.qry");
        for (places = 0;; ++places) {
            const CancelToken token;
            token.cancel_after(places);
            const auto done = new_file ? database.save_as(other, token) : database.save(token);
            if (done)
                break;
            REQUIRE(done.error().code == ErrorCode::cancelled);
            REQUIRE(done.error().message == "the save was cancelled");
            REQUIRE(token.late_questions() <= 8); // one for each worker
            // Nothing else is left in the folder, and nothing is lost.
            REQUIRE(folder.count() == 1);
            REQUIRE(storage::read_file(path) == before);
            REQUIRE(database.path() == path);
            REQUIRE(answer(database, "SELECT count(*), sum(x) FROM t") == rows);
        }
        CHECK(places > 10);
        const std::string& saved = new_file ? other : path;
        CHECK(answer(open(saved), "SELECT count(*), sum(x) FROM t") == rows);
        if (new_file) {
            // Back to the old file, where the table is still missing.
            CHECK(storage::read_file(path) == before);
            std::filesystem::remove(other);
            database = open(path);
            REQUIRE(
                Connection(database).query("CREATE TABLE t AS SELECT a.n + 9 * b.n AS x, 'text' AS s FROM "
                                           "digits a, digits b, digits c, digits d, digits e, digits f"));
        }
    }
    // Too late is no error, and a save without changes has nothing to stop.
    const CancelToken cancelled;
    cancelled.cancel();
    CHECK(database.save(cancelled));
}

TEST_CASE("damage is not hidden by saving") {
    const Folder folder("damage");
    const std::string path = folder.file("music.qry");
    {
        Database database = open(path);
        REQUIRE(Connection(database).query("CREATE TABLE t AS SELECT 1 AS x"));
        REQUIRE(database.save());
        std::string bytes = *storage::read_file(path);
        ++bytes[storage::header_size];
        const auto file = storage::AtomicFile::create(path);
        REQUIRE((*file)->write(bytes));
        REQUIRE((*file)->commit());
    }
    const auto before = storage::read_file(path);
    Database database = open(path);
    REQUIRE(Connection(database).query("CREATE TABLE u AS SELECT 2 AS x"));
    CHECK(database.save().error().code == ErrorCode::damaged);
    CHECK(storage::read_file(path) == before);
    REQUIRE(Connection(database).query("DROP TABLE t"));
    CHECK(database.save());
    CHECK(answer(open(path), "SELECT x FROM u") == "2|");
}

TEST_CASE("the report on storage says what was chosen and why") {
    const Folder folder("report");
    Database database = open(folder.file("music.qry"));
    REQUIRE(
        Connection(database).query("CREATE TABLE t AS SELECT 7 AS x, NULL AS n UNION ALL SELECT 7, NULL"));
    CHECK(!storage_report(*database.catalogue().find("t")));
    REQUIRE(database.save());
    auto report = storage_report(*database.catalogue().find("t"));
    REQUIRE(report);
    const auto rows = report->next();
    REQUIRE(rows);
    std::string text;
    for (const Vector& column : rows->columns)
        text += to_text(column, 0) + "|";
    CHECK(text == "x|INTEGER|constant|8|4|0|1|expected bytes: constant 4, frame of reference 5, plain 8, run "
                  "length 9, dictionary 9|");
    CHECK(to_text(rows->columns[4], 1) == "0");
    CHECK(to_text(rows->columns[5], 1) == "2");
}

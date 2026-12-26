// Runs the .test files next to this one. A file has blocks with empty lines between them:
//
//   statement      SQL that has to work
//   query          SQL, ----, the types of the columns, and the rows with | between the values
//   error          SQL, ----, a part of the message
//
// An empty text is written as (empty). Lines with # are comments. Every file runs
// with several sizes of a chunk, from memory and from files, and the results have to be
// the same.
#include "engine/api/database.hpp"
#include "engine/common/text.hpp"
#include "engine/storage/table_file.hpp"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace quarry;

namespace {

struct Block {
    std::string kind;
    std::string sql;
    std::vector<std::string> expected;
    std::size_t line = 0;
};

std::vector<Block> read_blocks(const std::filesystem::path& path) {
    std::ifstream file(path);
    REQUIRE(file);
    std::vector<Block> blocks;
    std::string line;
    std::size_t number = 0;
    bool inside = false;
    bool after = false; // behind ----
    while (std::getline(file, line)) {
        ++number;
        if (line.ends_with('\r'))
            line.pop_back();
        if (line.starts_with('#'))
            continue;
        if (line.empty()) {
            inside = false;
        } else if (!inside) {
            blocks.push_back({line, "", {}, number});
            inside = true;
            after = false;
        } else if (line == "----") {
            after = true;
        } else if (after) {
            blocks.back().expected.push_back(line);
        } else {
            blocks.back().sql += line + "\n";
        }
    }
    return blocks;
}

std::vector<std::string> render(QueryResult& result) {
    std::vector<std::string> lines(1);
    for (const ColumnInfo& column : result.columns())
        lines[0] += (lines[0].empty() ? "" : " | ") + column.type.to_string();
    while (const auto chunk = result.next()) {
        for (std::size_t row = 0; row < chunk->size; ++row) {
            std::string line;
            for (std::size_t index = 0; index < chunk->columns.size(); ++index) {
                const std::string value = to_text(chunk->columns[index], row);
                line += (index == 0 ? "" : " | ") + (value.empty() ? "(empty)" : value);
            }
            lines.push_back(line);
        }
    }
    return lines;
}

std::vector<std::filesystem::path> files() {
    std::vector<std::filesystem::path> result;
    for (const auto& entry : std::filesystem::directory_iterator(QUARRY_SQL_TESTS)) {
        if (entry.path().extension() == ".test")
            result.push_back(entry.path());
    }
    std::ranges::sort(result);
    return result;
}

/// Whether the query has an ORDER BY outside of all parentheses, or shows a plan.
bool is_ordered(const std::string& sql) {
    std::string outside;
    int depth = 0;
    for (const char character : sql) {
        depth += character == '(' ? 1 : 0;
        if (depth == 0)
            outside += character;
        depth -= character == ')' ? 1 : 0;
    }
    return outside.contains("order by") || sql.starts_with("explain");
}

class TextSink : public storage::ByteSink {
  public:
    Result<void> write(std::string_view bytes) override {
        text += bytes;
        return {};
    }
    std::string text;
};

/// Puts every table into a file, from which the next queries read it.
void store_tables(Database& database) {
    for (const storage::TablePtr& table : database.catalogue().tables()) {
        if (table->stored)
            continue;
        TextSink file;
        storage::TableWriter writer(file);
        REQUIRE(writer.write(*table));
        REQUIRE(writer.finish());
        const auto stored = storage::open_tables(storage::memory_source(std::move(file.text)));
        REQUIRE(stored);
        REQUIRE(database.drop(table->name));
        REQUIRE(database.create(stored->front()));
    }
}

} // namespace

namespace {

/// How many threads run a query, and with how much memory.
struct Way {
    std::size_t threads;
    std::size_t morsel_rows;
    std::uint64_t memory;
    const char* name;
};

std::vector<Way> ways() {
    if (!Workers::has_threads() || !storage::SpillFiles::are_possible())
        return {{1, 0, 0, ""}};
    return {{1, 0, 0, ""}, {8, 2, 0, ", 8 threads"}, {8, 2, 16'000, ", 8 threads with little memory"}};
}

} // namespace

TEST_CASE("SQL files", "[sql]") {
    const std::filesystem::path path = GENERATE(from_range(files()));
    const std::size_t vector_size = GENERATE(std::size_t{1}, std::size_t{3}, default_vector_size);
    // All rules, without each of them, and without all.
    const std::size_t left_out = GENERATE(range(std::size_t{0}, opt::all_rules().size() + 2));
    const bool from_file = GENERATE(false, true);
    const Way way = GENERATE(from_range(ways()));
    Options options{.vector_size = vector_size,
                    .threads = way.threads,
                    .memory_limit = way.memory,
                    .morsel_rows = way.morsel_rows};
    std::string rules;
    if (left_out > opt::all_rules().size()) {
        options.rules = opt::Rules::none();
        rules = " without all rules";
    } else if (left_out > 0) {
        const opt::RuleInfo& rule = opt::all_rules()[left_out - 1];
        options.rules.*rule.enabled = false;
        rules = " without " + std::string(rule.name);
    }
    Database database(options);
    Connection connection(database);
    for (const Block& block : read_blocks(path)) {
        INFO(path.filename().string() << ":" << block.line << " with chunks of " << vector_size << rules
                                      << (from_file ? ", from a file" : "") << way.name << '\n'
                                      << block.sql);
        if (left_out > 0 && block.sql.starts_with("explain"))
            continue; // the plans differ, but not the results
        auto result = connection.query(block.sql);
        if (block.kind == "error") {
            REQUIRE_FALSE(result);
            REQUIRE(block.expected.size() == 1);
            const std::string message =
                result.error().message + (result.error().hint.empty() ? "" : "; " + result.error().hint);
            INFO(message);
            CHECK(message.contains(block.expected[0]));
            continue;
        }
        INFO((result ? "" : result.error().message));
        REQUIRE(result);
        if (block.kind == "query") {
            std::vector<std::string> rows = render(*result);
            std::vector<std::string> expected = block.expected;
            if (!is_ordered(block.sql)) {
                // The order of joins decides which row comes first.
                std::ranges::sort(rows.begin() + 1, rows.end());
                std::ranges::sort(expected.begin() + 1, expected.end());
            }
            CHECK(rows == expected);
        } else {
            CHECK(block.kind == "statement");
            if (from_file)
                store_tables(database);
        }
    }
}

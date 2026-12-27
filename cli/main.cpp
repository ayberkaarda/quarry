#include "engine/api/database.hpp"
#include "engine/api/sample.hpp"
#include "engine/common/text.hpp"
#include "engine/sql/parser.hpp"
#include "engine/storage/file.hpp"
#include "engine/storage/spill.hpp"
#include "interrupt.hpp"
#include "output.hpp"
#include "quarry/version.hpp"
#include "shell.hpp"

#include <CLI/CLI.hpp>

#include <algorithm>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace quarry::cli {

namespace {

struct LoadArguments {
    std::string file;
    std::string table;
    std::string delimiter;
    std::vector<std::string> types;
    bool header = false;
    bool no_header = false;
    bool skip_bad = false;
};

/// "price=DECIMAL(15,2)"
Result<void> change_type(storage::CsvShape& shape, const std::string& change) {
    const std::size_t split = std::min(change.rfind('='), change.size());
    const std::string name = change.substr(0, split);
    const auto read = [&]() -> Result<Type> {
        QUARRY_TRY_CONST(
            type, sql::parse_type(std::string_view(change).substr(std::min(split + 1, change.size()))));
        return Type::from_name(type.name, type.parameters);
    };
    const auto type = read();
    if (!type) {
        return fail(type.error().code, "--type " + change + ": " + type.error().message,
                    type.error().hint.empty() ? "write it like price=DECIMAL(15,2)" : type.error().hint);
    }
    std::vector<std::string_view> names;
    for (std::size_t index = 0; index < shape.columns.size(); ++index) {
        ColumnInfo& column = shape.columns[index];
        if (same_name(column.name, name)) {
            column.type = *type;
            shape.guessed[index] = false;
            return {};
        }
        names.push_back(column.name);
    }
    const std::string_view close = closest_name(name, names);
    return fail(ErrorCode::binding, "the file has no column " + name,
                close.empty() ? "" : "did you mean " + std::string(close) + "?");
}

int complain(const Error& error, std::string_view query = {}) {
    const std::string text = render(error, query);
    static_cast<void>(std::fflush(stdout)); // what came before the error stays before it
    static_cast<void>(std::fwrite(text.data(), 1, text.size(), stderr));
    return 1;
}

int run_queries(Database& database, const std::string& text, Format format,
                const std::vector<std::string>& orders) {
    Connection connection(database);
    connection.set_join_orders(orders);
    connection.set_cancel_token(interrupt_token());
    const Interruptible running;
    const auto done = connection.run(text, [&](QueryResult result) { write_out(render(result, format)); });
    const int code = done ? 0 : complain(done.error(), text);
    // Also after an error or Ctrl+C, because the statements before it have worked.
    running.go_on();
    const auto saved = database.save(interrupt_token());
    return saved ? code : complain(saved.error());
}

Result<void> load(Database& database, const LoadArguments& arguments, bool quiet) {
    storage::CsvOptions options;
    if (!arguments.delimiter.empty())
        options.delimiter = arguments.delimiter == "\\t" ? '\t' : arguments.delimiter[0];
    if (arguments.header)
        options.header = true;
    if (arguments.no_header)
        options.header = false;
    const Interruptible running;
    const WorkOptions work{&database.workers(), interrupt_token()};
    QUARRY_TRY(content, storage::read_file(arguments.file, work));
    const DiscardAtEnd text(work.workers, content, content.size());
    QUARRY_TRY(shape, storage::inspect_csv(content, options));
    for (const std::string& change : arguments.types)
        QUARRY_CHECK(change_type(shape, change));
    // The report goes to the other channel if a query writes its result.
    const auto report = [&](const std::string& text) {
        static_cast<void>(std::fwrite(text.data(), 1, text.size(), quiet ? stderr : stdout));
    };
    report(render(shape));
    std::string name = arguments.table;
    if (name.empty()) {
        // As UTF-8 and not in the code page of the system.
        const std::u8string path(arguments.file.begin(), arguments.file.end());
        const std::u8string stem = std::filesystem::path(path).stem().u8string();
        name.assign(stem.begin(), stem.end());
    }
    QUARRY_TRY(loaded, storage::load_csv(content, shape, name, {.work = work}));
    report(render(loaded));
    const std::size_t bad = loaded.bad.size();
    const std::size_t rows = loaded.table->rows;
    if (bad > 0 && !arguments.skip_bad) {
        return fail(ErrorCode::conversion,
                    std::to_string(bad) + " of " + std::to_string(rows + bad) +
                        " rows do not fit, and nothing was loaded",
                    "change a type with --type column=TYPE, or leave these rows out with --skip-bad");
    }
    QUARRY_CHECK(database.create(std::move(loaded.table)));
    QUARRY_CHECK(database.save(interrupt_token()));
    report(std::to_string(rows) + " rows in table " + name +
           (bad > 0 ? ", " + std::to_string(bad) + " left out" : "") + "\n");
    return {};
}

Result<void> open_sample(Database& database) {
    QUARRY_TRY(tables, sample_tables({&database.workers(), interrupt_token()}));
    for (storage::TablePtr& table : tables)
        QUARRY_CHECK(database.create(std::move(table)));
    return database.save(interrupt_token());
}

int run(int argc, char** argv) {
    CLI::App app{"Columnar SQL engine with a visible query plan", "quarry"};
    argv = app.ensure_utf8(argv);
    use_binary_streams();
    app.set_version_flag("--version", "quarry " + std::string(version));
    app.footer("Without a command a shell reads SQL from the terminal or from a pipe.");
    std::string path;
    app.add_option("database", path,
                   "A .qry file with tables, which is created if it does not exist. Without one, tables live "
                   "in memory");
    std::string query;
    app.add_option("-c", query, "Run these statements and stop");
    Format format = Format::table;
    const std::map<std::string, Format> formats = {
        {"table", Format::table}, {"csv", Format::csv}, {"json", Format::json}};
    app.add_option("--format", format, "How results are written: table, csv or json")
        ->transform(CLI::CheckedTransformer(formats, CLI::ignore_case).description(""));
    Options options;
    app.add_option("--max-rows", options.max_result_rows, "Stop a query whose result has more rows")
        ->capture_default_str();
    app.add_option("--vector-size", options.vector_size, "Rows that are computed at once, for tests")
        ->check(CLI::Range(std::size_t{1}, default_vector_size));
    app.add_option("--threads", options.threads,
                   "Threads that work on a statement; without it as many as the processor has")
        ->check(CLI::Range(std::size_t{1}, std::size_t{1'024}));
    app.add_option("--memory", options.memory_limit,
                   "The most memory for the joins, aggregates and sorts of a query, like 256MB. What has no "
                   "room goes to temporary files")
        ->transform(CLI::AsSizeValue(false))
        ->type_name("SIZE");
    app.add_option("--spill-folder", options.spill_folder,
                   "Where these files go; without it to the folder of the system for temporary files")
        ->check(CLI::ExistingDirectory);
    app.add_option("--morsel-rows", options.morsel_rows,
                   "Rows of a table in memory that a thread takes at once, for tests");
    app.add_option("--worker-memory", options.worker_memory,
                   "With --memory, bytes of a step that are worth another thread, for tests");
    std::map<std::string, bool opt::Rules::*> rules;
    std::string rule_names;
    for (const opt::RuleInfo& rule : opt::all_rules()) {
        rules.emplace(rule.name, rule.enabled);
        rule_names += (rule_names.empty() ? "" : ", ") + std::string(rule.name);
    }
    std::vector<std::string> without;
    app.add_option("--without", without, "Plan without a rule, for tests: " + rule_names)
        ->check(CLI::IsMember(&rules).description(""))
        ->allow_extra_args(false);
    const std::map<std::string, opt::StatisticsUse> uses = {{"real", opt::StatisticsUse::real},
                                                            {"none", opt::StatisticsUse::none},
                                                            {"wrong", opt::StatisticsUse::wrong}};
    app.add_option("--statistics", options.statistics,
                   "What the planner knows about the tables, for tests: real, none or wrong")
        ->transform(CLI::CheckedTransformer(uses).description(""));
    bool sample = false;
    app.add_flag(
        "--sample", sample,
        "Make the tables of the studio: stations, tracks, credits and plays. They have made-up data");
    std::vector<std::string> orders;
    app.add_option("--order", orders, "Join in this order, as EXPLAIN (ORDERS) writes it: \"((a b) c)\"")
        ->allow_extra_args(false);

    LoadArguments arguments;
    CLI::App* const command = app.add_subcommand(
        "load", "Read a CSV file into a new table, show its types and the rows that do not fit");
    command->fallthrough();
    command->add_option("file", arguments.file, "The CSV file")->required();
    command->add_option("--table", arguments.table, "Name of the table; without it the name of the file");
    command
        ->add_option("--delimiter", arguments.delimiter,
                     "Separator, one character or \\t; without it the file decides")
        ->check([](const std::string& text) {
            return text.size() == 1 || text == "\\t" ? "" : "one character is needed";
        });
    CLI::Option* const header = command->add_flag("--header", arguments.header, "The first line has names");
    command->add_flag("--no-header", arguments.no_header, "The first line has data")->excludes(header);
    command->add_option("--type", arguments.types, "Another type for a column: name=TYPE")
        ->allow_extra_args(false);
    command->add_flag("--skip-bad", arguments.skip_bad, "Load the other rows if some do not fit");
    CLI11_PARSE(app, argc, argv);
    for (const std::string& rule : without)
        options.rules.*rules.at(rule) = false;

    handle_interrupts();
    // What a crash or a power cut has left. If it does not work, the next start tries it again.
    storage::SpillFiles::remove_old(options.spill_folder);
    auto opened = path.empty() ? Result<Database>(Database(options)) : Database::open(path, options);
    if (!opened)
        return complain(opened.error());
    Database& database = *opened;
    if (sample) {
        const Interruptible running;
        const auto made = open_sample(database);
        if (!made)
            return complain(made.error());
    }
    if (command->parsed()) {
        const bool more = !query.empty();
        if (const auto loaded = load(database, arguments, more); !loaded)
            return complain(loaded.error());
        return more ? run_queries(database, query, format, orders) : 0;
    }
    if (app.count("-c") > 0)
        return run_queries(database, query, format, orders);
    return run_shell(database, format, orders);
}

} // namespace

} // namespace quarry::cli

int main(int argc, char** argv) {
    try {
        return quarry::cli::run(argc, argv);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "quarry: %s\n", error.what());
        return 70;
    }
}

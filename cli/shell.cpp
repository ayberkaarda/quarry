#include "shell.hpp"

#include "engine/api/storage_report.hpp"
#include "engine/sql/token.hpp"
#include "engine/storage/table_file.hpp"
#include "interrupt.hpp"

#include <array>
#include <cstdio>
#include <format>
#include <iostream>
#include <string>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

namespace quarry::cli {

namespace {

bool is_terminal() {
#ifdef _WIN32
    return _isatty(_fileno(stdin)) != 0;
#else
    return isatty(fileno(stdin)) != 0;
#endif
}

constexpr std::string_view help = "SQL ends with a semicolon.\n"
                                  ".tables           the tables and their columns\n"
                                  ".columns TABLE    how the columns of a table are stored\n"
                                  ".save [FILE]      write all tables, to a new file or to the open one\n"
                                  ".check            read the whole file and look for damage\n"
                                  ".format NAME      write results as table, csv or json\n"
                                  ".order ORDER      join in this order, as EXPLAIN (ORDERS) writes it\n"
                                  ".order            let the engine decide again\n"
                                  ".help             this text\n"
                                  ".quit             end the shell\n";

std::string describe(const Database& database) {
    std::string text;
    for (const auto& table : database.catalogue().tables()) {
        text += std::format("{} ({} rows)\n", table->name, table->rows);
        for (const ColumnInfo& column : table->columns)
            text += std::format("  {} {}\n", column.name, column.type.to_string());
    }
    return text.empty() ? "there are no tables\n" : text;
}

Result<void> check(const Database& database) {
    for (const storage::TablePtr& table : database.catalogue().tables()) {
        if (table->stored)
            QUARRY_CHECK(storage::verify(*table->stored));
    }
    return {};
}

/// Whether the text ends with a semicolon that is no part of a text or comment.
bool is_complete(const std::string& text) {
    const auto tokens = sql::tokenize(text);
    if (!tokens) {
        // An open quote goes on in the next line. Other mistakes are reported now.
        const auto& where = tokens.error().where;
        const std::string mistake = where ? text.substr(where->begin, where->end - where->begin) : "";
        return mistake != "'" && mistake != "\"" && mistake != "/*";
    }
    return tokens->size() == 1 || (*tokens)[tokens->size() - 2].is_symbol(";");
}

} // namespace

void use_binary_streams() {
#ifdef _WIN32
    for (std::FILE* const stream : {stdin, stdout}) {
        if (_isatty(_fileno(stream)) == 0)
            static_cast<void>(_setmode(_fileno(stream), _O_BINARY));
    }
#endif
}

void write_out(std::string_view text) {
    static_cast<void>(std::fwrite(text.data(), 1, text.size(), stdout));
    static_cast<void>(std::fflush(stdout));
}

int run_shell(Database& database, Format format, const std::vector<std::string>& orders) {
    const bool terminal = is_terminal();
    if (terminal) {
        const std::size_t tables = database.catalogue().tables().size();
        write_out(database.path().empty()
                      ? "Tables live in memory until the shell ends, or until .save FILE.\n"
                      : std::format("{}: {} table{}. Changes are saved after every statement.\n",
                                    database.path(), tables, tables == 1 ? "" : "s"));
        write_out(".help shows the commands.\n");
    }
    // What a command or a statement has done, whether it worked, and whether the shell goes on.
    const auto report = [&](const Result<void>& done, std::string_view sql) {
        if (!done) {
            const std::string message = render(done.error(), sql);
            static_cast<void>(std::fflush(stdout)); // what came before the error stays before it
            static_cast<void>(std::fwrite(message.data(), 1, message.size(), stderr));
        }
        return done.has_value() || terminal;
    };
    Connection connection(database);
    connection.set_join_orders(orders);
    connection.set_cancel_token(interrupt_token());
    std::string text;
    std::string line;
    /// Returns whether the shell goes on.
    const auto run = [&] {
        const Interruptible running;
        const auto done =
            connection.run(text, [&](QueryResult result) { write_out(render(result, format)); });
        const bool worked = report(done, text);
        text.clear();
        // Also after an error or Ctrl+C, because the statements before it have worked.
        running.go_on();
        return report(database.save(interrupt_token()), {}) && worked;
    };
    const auto columns = [&](std::string_view name) -> Result<void> {
        const storage::TablePtr table = database.catalogue().find(name);
        if (!table)
            return fail(ErrorCode::binding, std::format("there is no table {}", name));
        QUARRY_TRY(result, storage_report(*table));
        write_out(render(result, format));
        return {};
    };
    const auto command = [&] {
        const std::size_t space = line.find(' ');
        const std::string argument = space == std::string::npos ? "" : line.substr(space + 1);
        if (line == ".tables") {
            write_out(describe(database));
        } else if (line.starts_with(".columns ")) {
            return report(columns(argument), {});
        } else if (line == ".save" && database.path().empty()) {
            return report(fail(ErrorCode::file, "no file is open", "name one with .save FILE"), {});
        } else if (line == ".save") {
            const Interruptible running;
            return report(database.save(interrupt_token()), {});
        } else if (line.starts_with(".save ")) {
            const Interruptible running;
            return report(database.save_as(argument, interrupt_token()), {});
        } else if (line == ".check") {
            const auto done = check(database);
            if (done)
                write_out("no damage was found\n");
            return report(done, {});
        } else if (line == ".order") {
            connection.set_join_orders({});
        } else if (line.starts_with(".order ")) {
            connection.set_join_orders({argument});
        } else if (line == ".format table" || line == ".format csv" || line == ".format json") {
            format = line.ends_with("table") ? Format::table
                     : line.ends_with("csv") ? Format::csv
                                             : Format::json;
        } else {
            write_out(help);
        }
        return true;
    };
    while (true) {
        if (terminal)
            write_out(text.empty() ? "quarry> " : "   ...> ");
        if (!std::getline(std::cin, line))
            break;
        if (line.ends_with('\r'))
            line.pop_back();
        if (text.empty() && line.starts_with('.')) {
            if (line == ".quit" || line == ".exit")
                return 0;
            if (!command())
                return 1;
            continue;
        }
        if (text.empty() && line.find_first_not_of(" \t") == std::string::npos)
            continue;
        text += line + '\n';
        if (line.find(';') != std::string::npos && is_complete(text) && !run())
            return 1;
    }
    const auto rest = sql::tokenize(text);
    if ((!rest || rest->size() > 1) && !run())
        return 1;
    return 0;
}

} // namespace quarry::cli

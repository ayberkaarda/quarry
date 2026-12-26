#include "shell.hpp"

#include "engine/sql/token.hpp"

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
                                  ".format NAME      write results as table, csv or json\n"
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

int run_shell(const Database& database, Format format) {
    const bool terminal = is_terminal();
    if (terminal)
        write_out("Tables live in memory until the shell ends. .help shows the commands.\n");
    Connection connection(database);
    std::string text;
    std::string line;
    /// Returns whether the shell goes on.
    const auto run = [&] {
        const auto done =
            connection.run(text, [&](QueryResult result) { write_out(render(result, format)); });
        if (!done) {
            const std::string message = render(done.error(), text);
            static_cast<void>(std::fwrite(message.data(), 1, message.size(), stderr));
        }
        text.clear();
        return done.has_value() || terminal;
    };
    const auto command = [&] {
        if (line == ".tables") {
            write_out(describe(database));
        } else if (line == ".format table" || line == ".format csv" || line == ".format json") {
            format = line.ends_with("table") ? Format::table
                     : line.ends_with("csv") ? Format::csv
                                             : Format::json;
        } else {
            write_out(help);
        }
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
            command();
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

// Any text as SQL. Whatever the parser accepts has to be printed as SQL that
// it reads as the same tree.
#include "engine/sql/parser.hpp"
#include "engine/sql/print.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

namespace {

[[noreturn]] void complain(const char* problem, const std::string& printed, const std::string& detail) {
    std::fprintf(stderr, "%s\n%s\n%s\n", problem, printed.c_str(), detail.c_str());
    std::abort();
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view text(reinterpret_cast<const char*>(data), size); // NOLINT(*-reinterpret-cast)
    const auto statements = quarry::sql::parse(text);
    if (!statements) {
        const auto& where = statements.error().where;
        if (where && (where->begin > where->end || where->end > size)) {
            complain("the place of the error is outside of the text", statements.error().message, {});
        }
        return 0;
    }
    for (const auto& statement : *statements) {
        const std::string printed = print(statement);
        const auto again = quarry::sql::parse_one(printed);
        if (!again) {
            // More parentheses than before can reach a limit, but nothing else may go wrong.
            if (again.error().code == quarry::ErrorCode::limit)
                continue;
            complain("the printed text is not accepted", printed, again.error().message);
        }
        if (const std::string second = print(*again); second != printed) {
            complain("the printed text has another meaning", printed, second);
        }
    }
    return 0;
}

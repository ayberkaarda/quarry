// The engine as functions for JavaScript. studio/src/engine/core.ts calls them.
//
// Texts go in through `quarry_argument`, and every request takes the ones that were added since the last.
// A request gives 1 if it has worked. Its answer or its error is JSON, at `quarry_reply` until the next.
#include "engine/api/studio.hpp"
#include "engine/common/guard.hpp"
#include "quarry/version.hpp"

#include <emscripten/emscripten.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// Both are functions of the module, which the caller gives when it creates it. A worker sees no message while
// a request runs, so it has to look itself.
// NOLINTBEGIN
EM_JS(int, ask_if_cancelled, (), { return Module.isCancelled() ? 1 : 0; });
EM_JS(void, report_bytes, (double bytes), { Module.onBytes(bytes); });
// NOLINTEND

namespace {

using namespace quarry;

/// Asking takes much longer than the loops need between two questions.
constexpr double milliseconds_between_questions = 20;
double last_question = 0; // or the beginning of the request

bool poll() {
    if (emscripten_get_now() - last_question < milliseconds_between_questions)
        return false;
    const bool result = ask_if_cancelled() != 0;
    last_question = emscripten_get_now();
    return result;
}

const CancelToken& token() {
    static const CancelToken result = [] {
        CancelToken made;
        made.ask(poll);
        return made;
    }();
    return result;
}

Studio& studio() {
    static Studio result({}, token());
    return result;
}

std::vector<std::string> arguments;
std::string reply;

std::vector<std::string> take_arguments() { return std::exchange(arguments, {}); }

int answer(Result<std::string> result, std::string_view query = {}) {
    if (result) {
        reply = std::move(*result);
        return 1;
    }
    auto text = guarded([&]() -> Result<std::string> { return error_json(result.error(), query); });
    // Short texts need no memory. The caller knows what an empty one means.
    reply = text ? std::move(*text) : "";
    return 0;
}

/// Runs a request that begins without a cancel.
template <class Request>
int ask(Request request) {
    reply = {};
    token().reset();
    last_question = emscripten_get_now();
    const std::vector<std::string> texts = take_arguments();
    return answer(guarded([&] { return request(texts); }), texts.empty() ? std::string_view() : texts[0]);
}

/// The query, then `rules` names of rules, then orders of joins.
StudioRun plan_options(const std::vector<std::string>& texts, unsigned rules) {
    StudioRun how;
    const auto first = texts.begin() + 1;
    how.disabled_rules.assign(first, first + static_cast<std::ptrdiff_t>(rules));
    how.join_orders.assign(first + static_cast<std::ptrdiff_t>(rules), texts.end());
    return how;
}

} // namespace

extern "C" {

EMSCRIPTEN_KEEPALIVE const char* quarry_version() {
    static_assert(quarry::version.data()[quarry::version.size()] == '\0');
    return quarry::version.data();
}

EMSCRIPTEN_KEEPALIVE const char* quarry_reply() { return reply.data(); }
EMSCRIPTEN_KEEPALIVE std::size_t quarry_reply_size() { return reply.size(); }

/// Where to write the bytes of the next text, or null if there is no room.
EMSCRIPTEN_KEEPALIVE char* quarry_argument(std::size_t size) {
    const auto made = guarded([&]() -> Result<char*> { return arguments.emplace_back(size, '\0').data(); });
    if (made)
        return *made;
    arguments.clear();
    return nullptr;
}

EMSCRIPTEN_KEEPALIVE int quarry_open_sample() {
    return ask([](const auto&) { return studio().open_sample(); });
}
EMSCRIPTEN_KEEPALIVE int quarry_tables() {
    return ask([](const auto&) { return studio().tables(); });
}
EMSCRIPTEN_KEEPALIVE int quarry_storage() {
    return ask([](const auto& texts) { return studio().storage(texts.at(0)); });
}
EMSCRIPTEN_KEEPALIVE int quarry_drop_table() {
    return ask([](const auto& texts) { return studio().drop_table(texts.at(0)); });
}

/// The number of the file, for the functions below. The argument is its name.
EMSCRIPTEN_KEEPALIVE int quarry_add_csv(std::size_t bytes) {
    return ask([&](const auto& texts) -> Studio::Answer {
        QUARRY_TRY_CONST(id, studio().add_csv(texts.at(0), bytes));
        return std::to_string(id);
    });
}
/// Where its bytes belong.
EMSCRIPTEN_KEEPALIVE char* quarry_csv_bytes(unsigned file) { return studio().csv_bytes(file); }
/// Both are -1 if they have to be guessed.
EMSCRIPTEN_KEEPALIVE int quarry_inspect_csv(unsigned file, int delimiter, int header) {
    return ask([&](const auto&) {
        storage::CsvOptions options;
        if (delimiter >= 0)
            options.delimiter = static_cast<char>(delimiter);
        if (header >= 0)
            options.header = header != 0;
        return studio().inspect_csv(file, options);
    });
}
/// The arguments are the names of all columns and then their types.
EMSCRIPTEN_KEEPALIVE int quarry_check_csv(unsigned file) {
    return ask([&](const auto& texts) {
        const auto middle = texts.begin() + static_cast<std::ptrdiff_t>(texts.size() / 2);
        return studio().check_csv(file, {texts.begin(), middle}, {middle, texts.end()},
                                  [](std::size_t bytes) { report_bytes(static_cast<double>(bytes)); });
    });
}
EMSCRIPTEN_KEEPALIVE int quarry_keep_csv(unsigned file) {
    return ask([&](const auto& texts) { return studio().keep_csv(file, texts.at(0)); });
}
EMSCRIPTEN_KEEPALIVE void quarry_drop_csv(unsigned file) { studio().drop_csv(file); }

EMSCRIPTEN_KEEPALIVE int quarry_prepare(unsigned rules) {
    return ask([&](const auto& texts) { return studio().prepare(texts.at(0), plan_options(texts, rules)); });
}
/// 0 bytes of memory are no limit.
EMSCRIPTEN_KEEPALIVE int quarry_run(unsigned rules, double memory, int with_rows, int keep_others) {
    return ask([&](const auto& texts) {
        StudioRun how = plan_options(texts, rules);
        how.memory_limit = static_cast<std::uint64_t>(memory);
        how.with_rows = with_rows != 0;
        how.keep_others = keep_others != 0;
        return studio().run(texts.at(0), how);
    });
}
/// What the last run has done, also if it ended with an error.
EMSCRIPTEN_KEEPALIVE int quarry_done() {
    return ask([](const auto&) { return studio().done(); });
}
EMSCRIPTEN_KEEPALIVE int quarry_rows(unsigned result, std::size_t begin, std::size_t count) {
    return ask([&](const auto&) { return studio().rows(result, begin, count); });
}
EMSCRIPTEN_KEEPALIVE void quarry_free_result(unsigned result) { studio().free_result(result); }
}

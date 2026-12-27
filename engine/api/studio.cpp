#include "engine/api/studio.hpp"

#include "engine/api/sample.hpp"
#include "engine/api/storage_report.hpp"
#include "engine/common/guard.hpp"
#include "engine/common/json.hpp"
#include "engine/sql/parser.hpp"
#include "engine/storage/csv_reader.hpp"
#include "engine/storage/file.hpp"
#include "engine/storage/table_file.hpp"

#include <algorithm>
#include <chrono>
#include <format>
#include <utility>

namespace quarry {

namespace {

using storage::Table;
using storage::TablePtr;

constexpr std::size_t most_bad_rows = 1'000; // that are listed
constexpr std::size_t preview_records = 50;
constexpr std::size_t preview_bytes = 1'000; // of a field
constexpr std::size_t record_bytes = 1'000;
constexpr std::size_t most_rows_at_once = 10'000;

std::string_view name_of(ErrorCode code) {
    switch (code) {
    case ErrorCode::syntax:
        return "syntax";
    case ErrorCode::unsupported:
        return "unsupported";
    case ErrorCode::binding:
        return "binding";
    case ErrorCode::overflow:
        return "overflow";
    case ErrorCode::conversion:
        return "conversion";
    case ErrorCode::division:
        return "division by zero";
    case ErrorCode::cardinality:
        return "cardinality";
    case ErrorCode::limit:
        return "limit";
    case ErrorCode::memory:
        return "memory";
    case ErrorCode::cancelled:
        return "cancelled";
    case ErrorCode::file:
        return "file";
    case ErrorCode::damaged:
        return "damaged";
    }
    return "engine";
}

void write_columns(JsonWriter& out, const std::vector<ColumnInfo>& columns) {
    out.list("columns", columns, [&](const ColumnInfo& column) {
        out.open('{');
        out.key("name").value(column.name);
        out.key("type").value(column.type.to_string());
        out.close('}');
    });
}

/// A text, or null if it is empty.
void write_text(JsonWriter& out, std::string_view name, std::string_view text) {
    out.key(name);
    if (text.empty()) {
        out.null();
    } else {
        out.value(text);
    }
}

/// Keeps what is written to it.
class MemorySink : public storage::ByteSink {
  public:
    [[nodiscard]] Result<void> write(std::string_view bytes) override {
        text_ += bytes;
        return {};
    }
    std::string take() { return std::move(text_); }

  private:
    std::string text_;
};

/// The table as a file in memory, which knows how each column is stored.
Result<TablePtr> as_file(const TablePtr& table, const WorkOptions& work) {
    MemorySink sink;
    storage::TableWriter writer(sink, work);
    QUARRY_CHECK(writer.write(*table));
    QUARRY_CHECK(writer.finish());
    QUARRY_TRY_CONST(tables, storage::open_tables(storage::memory_source(sink.take())));
    return tables.at(0);
}

/// Adds rows to an array that is open.
void write_rows(JsonWriter& out, const DataChunk& chunk) {
    for (std::size_t row = 0; row < chunk.size; ++row) {
        out.open('[');
        for (const Vector& column : chunk.columns) {
            if (column.is_valid(row)) {
                out.value(to_text(column, row));
            } else {
                out.null();
            }
        }
        out.close(']');
    }
}

} // namespace

std::string error_json(const Error& error, std::string_view query) {
    JsonWriter out;
    out.open('{');
    out.key("code").value(name_of(error.code));
    out.key("message").value(error.message);
    write_text(out, "hint", error.hint);
    out.key("where");
    if (error.where) {
        const std::string_view before =
            query.substr(0, std::min<std::size_t>(error.where->begin, query.size()));
        out.open('{');
        out.key("begin").value(std::uint64_t{error.where->begin});
        out.key("end").value(std::uint64_t{error.where->end});
        out.key("line").value(static_cast<std::uint64_t>(std::ranges::count(before, '\n')) + 1);
        out.close('}');
    } else {
        out.null();
    }
    const ErrorDetails details = error.details ? *error.details : ErrorDetails{};
    write_text(out, "replacement", details.replacement);
    out.key("memory");
    if (details.memory) {
        out.open('{');
        out.key("step").value(details.memory->step);
        out.key("neededBytes").value(details.memory->needed);
        out.key("availableBytes").value(details.memory->available);
        out.key("limitBytes").value(details.memory->limit);
        out.close('}');
    } else {
        out.null();
    }
    out.close('}');
    return out.take();
}

Studio::Studio(Options options, CancelToken cancel)
    : database_(std::move(options)), cancel_(std::move(cancel)) {}

Result<void> Studio::put(const std::vector<TablePtr>& tables, Origin origin) {
    // What can fail comes first, so that no table is lost.
    std::map<std::string, Source> sources = sources_;
    for (const TablePtr& table : tables)
        sources.insert_or_assign(lower_case(table->name), Source{table, origin});
    QUARRY_CHECK(database_.replace(tables));
    std::swap(sources_, sources);
    return {};
}

std::string Studio::tables_json() {
    JsonWriter out;
    out.open('[');
    std::map<std::string, Source> sources;
    for (const TablePtr& table : database_.catalogue().tables()) {
        const std::string name = lower_case(table->name);
        // Adding rows makes a new table, so one that has only grown is still the same for people.
        const auto known = sources_.find(name);
        const TablePtr before = known == sources_.end() ? nullptr : known->second.table.lock();
        const bool same =
            before != nullptr &&
            (before == table || (before->columns == table->columns && before->rows <= table->rows));
        const Origin origin = same ? known->second.origin : Origin::query;
        sources.emplace(name, Source{table, origin});
        out.open('{');
        out.key("name").value(table->name);
        out.key("rows").value(std::uint64_t{table->rows});
        write_columns(out, table->columns);
        out.key("origin").value(origin == Origin::sample ? "sample"
                                : origin == Origin::csv  ? "csv"
                                                         : "query");
        out.close('}');
    }
    sources_ = std::move(sources);
    out.close(']');
    return out.take();
}

Studio::Answer Studio::open_sample() {
    return guarded([&]() -> Answer {
        QUARRY_TRY_CONST(tables, sample_tables({&database_.workers(), cancel_}));
        QUARRY_CHECK(put(tables, Origin::sample));
        return tables_json();
    });
}

Studio::Answer Studio::tables() {
    return guarded([&]() -> Answer { return tables_json(); });
}

Studio::Answer Studio::storage(std::string_view name) {
    return guarded([&]() -> Answer {
        const TablePtr table = database_.catalogue().find(name);
        if (table == nullptr)
            return fail(ErrorCode::binding, std::format("there is no table {}", name));
        QUARRY_TRY_CONST(stored, as_file(table, {&database_.workers(), cancel_}));
        QUARRY_TRY(report, storage_report(*stored));
        JsonWriter out;
        out.open('[');
        while (const auto chunk = report.next()) {
            for (std::size_t row = 0; row < chunk->size; ++row) {
                const auto text = [&](std::size_t column) { return to_text(chunk->columns[column], row); };
                out.open('{');
                out.key("column").value(text(0));
                out.key("type").value(text(1));
                out.key("encoding").value(text(2));
                out.key("reason").value(text(7));
                out.key("nulls").raw(text(5));
                out.key("distinct").raw(text(6));
                out.key("plainBytes").raw(text(3));
                out.key("storedBytes").raw(text(4));
                out.close('}');
            }
        }
        out.close(']');
        return out.take();
    });
}

Studio::Answer Studio::drop_table(std::string_view table) {
    return guarded([&]() -> Answer {
        if (!database_.drop(table))
            return fail(ErrorCode::binding, std::format("there is no table {}", table));
        return "null";
    });
}

Result<Studio::CsvFile*> Studio::file(std::uint32_t id) {
    const auto found = files_.find(id);
    if (found == files_.end())
        return fail(ErrorCode::file, "the file is not open any more", "choose it again");
    return &found->second;
}

Result<std::uint32_t> Studio::add_csv(std::string file_name, std::size_t bytes) {
    return guarded([&]() -> Result<std::uint32_t> {
        CsvFile file;
        file.name = std::move(file_name);
        file.text.resize(bytes);
        files_.emplace(++last_id_, std::move(file));
        return last_id_;
    });
}

char* Studio::csv_bytes(std::uint32_t file) {
    const auto found = files_.find(file);
    return found == files_.end() ? nullptr : found->second.text.data();
}

/// Without the folder and the ending, with letters that need no quotes in a query.
std::string Studio::free_name(std::string_view file_name) const {
    file_name = file_name.substr(file_name.find_last_of("/\\") + 1);
    if (const std::size_t dot = file_name.rfind('.'); dot != std::string_view::npos && dot > 0)
        file_name = file_name.substr(0, dot);
    static constexpr std::size_t longest = 60;
    std::string name;
    for (const char c : lower_case(file_name.substr(0, longest))) {
        const bool plain = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
        if (plain) {
            name += c;
        } else if (!name.empty() && name.back() != '_') {
            name += '_';
        }
    }
    while (name.ends_with('_'))
        name.pop_back();
    if (name.empty() || sql::name_text(name) != name)
        name = name.empty() ? "table_1" : "table_" + name;
    const storage::Catalogue catalogue = database_.catalogue();
    std::string result = name;
    for (std::size_t number = 2; catalogue.find(result) != nullptr; ++number)
        result = std::format("{}_{}", name, number);
    return result;
}

Studio::Answer Studio::inspect_csv(std::uint32_t id, const storage::CsvOptions& options) {
    return guarded([&]() -> Answer {
        QUARRY_TRY_CONST(csv, file(id));
        QUARRY_TRY(shape, storage::inspect_csv(csv->text, options));
        csv->shape = std::move(shape);
        csv->load.reset();
        JsonWriter out;
        out.open('{');
        out.key("id").value(std::uint64_t{id});
        out.key("fileName").value(csv->name);
        out.key("bytes").value(std::uint64_t{csv->text.size()});
        out.key("delimiter").value(std::string(1, csv->shape.delimiter));
        out.key("header").value(csv->shape.header);
        write_columns(out, csv->shape.columns);
        out.key("tableName").value(free_name(csv->name));
        out.key("sampledRecords").value(std::uint64_t{csv->shape.sampled});
        out.key("preview").open('[');
        storage::CsvReader reader(csv->text, csv->shape.delimiter);
        storage::CsvRecord record;
        bool header = csv->shape.header;
        for (std::size_t records = 0; records < preview_records && reader.next(record);) {
            const bool blank = record.problem.empty() && record.fields.size() == 1 &&
                               record.fields[0].text.empty() && !record.fields[0].quoted;
            if (blank && (header || csv->shape.columns.size() > 1))
                continue;
            if (std::exchange(header, false))
                continue;
            ++records;
            out.open('[');
            for (const storage::CsvField& field : record.fields) {
                if (field.text.empty() && !field.quoted) {
                    out.null();
                } else {
                    out.value(storage::excerpt(field.text, preview_bytes));
                }
            }
            out.close(']');
        }
        out.close(']');
        out.close('}');
        return out.take();
    });
}

Studio::Answer Studio::check_csv(std::uint32_t id, const std::vector<std::string>& names,
                                 const std::vector<std::string>& types,
                                 std::function<void(std::size_t)> progress) {
    return guarded([&]() -> Answer {
        QUARRY_TRY_CONST(csv, file(id));
        csv->load.reset();
        storage::CsvShape shape = csv->shape;
        if (names.size() != shape.columns.size() || types.size() != names.size()) {
            return fail(ErrorCode::binding,
                        std::format("the file has {} columns, not {}", shape.columns.size(), names.size()));
        }
        for (std::size_t index = 0; index < names.size(); ++index) {
            QUARRY_TRY_CONST(name, sql::parse_type(types[index]));
            QUARRY_TRY_CONST(type, Type::from_name(name.name, name.parameters));
            if (names[index].empty())
                return fail(ErrorCode::binding, std::format("column {} has no name", index + 1));
            if (std::ranges::any_of(names.begin(), names.begin() + static_cast<std::ptrdiff_t>(index),
                                    [&](const std::string& other) { return same_name(other, names[index]); }))
                return fail(ErrorCode::binding, std::format("there are two columns {}", names[index]));
            // A guess refuses values that would lose something, such as zeros in front of a number.
            shape.guessed[index] = shape.guessed[index] && type == shape.columns[index].type;
            shape.columns[index] = {names[index], type};
        }
        QUARRY_TRY(load, storage::load_csv(
                             csv->text, shape, "csv",
                             {.work = {&database_.workers(), cancel_}, .progress = std::move(progress)}));
        JsonWriter out;
        out.open('{');
        out.key("goodRows").value(std::uint64_t{load.table->rows});
        out.key("badRows").value(std::uint64_t{load.bad.size()});
        load.bad.resize(std::min(load.bad.size(), most_bad_rows));
        out.list("bad", load.bad, [&](const storage::BadRow& bad) {
            out.open('{');
            out.key("line").value(std::uint64_t{bad.line});
            write_text(out, "column", bad.column);
            out.key("expected").value(bad.expected);
            out.key("value").value(bad.value);
            out.key("reason").value(bad.reason);
            write_text(out, "hint",
                       bad.hint.empty() ? "" : "choose another type; VARCHAR keeps every value as it is");
            std::string_view record = std::string_view(csv->text).substr(bad.begin, bad.end - bad.begin);
            while (record.ends_with('\n') || record.ends_with('\r'))
                record.remove_suffix(1);
            out.key("record").value(storage::excerpt(record, record_bytes));
            out.close('}');
        });
        out.key("lines").value(std::uint64_t{load.lines});
        out.key("blankLines").value(std::uint64_t{load.blank});
        out.close('}');
        csv->load = std::move(load);
        return out.take();
    });
}

Studio::Answer Studio::keep_csv(std::uint32_t id, std::string name) {
    return guarded([&]() -> Answer {
        QUARRY_TRY_CONST(csv, file(id));
        if (!csv->load)
            return fail(ErrorCode::file, "the file was not checked yet");
        if (name.empty())
            return fail(ErrorCode::binding, "a table needs a name");
        if (database_.catalogue().find(name) != nullptr) {
            return fail(ErrorCode::binding, std::format("there is a table {} already", name),
                        "choose another name");
        }
        auto table = std::make_shared<Table>(*csv->load->table);
        table->name = std::move(name);
        QUARRY_CHECK(put({std::move(table)}, Origin::csv));
        files_.erase(id);
        return tables_json();
    });
}

Result<Connection> Studio::connection(const StudioRun& how) const {
    Connection result(database_);
    result.set_cancel_token(cancel_);
    result.set_join_orders(how.join_orders);
    Options& options = result.options();
    options.memory_limit = how.memory_limit;
    options.document = true;
    for (const std::string& name : how.disabled_rules) {
        const auto rule = std::ranges::find(opt::all_rules(), name, &opt::RuleInfo::name);
        if (rule == opt::all_rules().end())
            return fail(ErrorCode::binding, std::format("there is no rule {}", name));
        options.rules.*rule->enabled = false;
    }
    return result;
}

Studio::Answer Studio::prepare(std::string_view text, const StudioRun& how) {
    return guarded([&]() -> Answer {
        QUARRY_TRY(asked, connection(how));
        return asked.plan(text);
    });
}

Studio::Answer Studio::run(std::string_view text, const StudioRun& how) {
    forget_done();
    return guarded([&]() -> Answer {
        if (!how.keep_others)
            results_.clear();
        QUARRY_TRY(asked, connection(how));
        std::optional<QueryResult> last;
        const auto begin = std::chrono::steady_clock::now();
        QUARRY_CHECK(asked.run(text, [&](QueryResult result) {
            ++statements_;
            if (result.has_rows()) {
                last = std::move(result);
            } else {
                messages_.push_back(result.message());
            }
        }));
        const auto time = std::chrono::steady_clock::now() - begin;
        JsonWriter out;
        out.open('{');
        write_done(out);
        out.key("explained").value(last && last->is_explained());
        out.key("plan");
        if (last && last->document()) {
            out.raw(*last->document());
        } else {
            out.null();
        }
        out.key("tables");
        if (messages_.empty()) {
            out.null();
        } else {
            out.raw(tables_json());
        }
        out.key("milliseconds").milliseconds(time);
        out.key("result");
        if (last && how.with_rows) {
            out.open('{');
            out.key("id").value(std::uint64_t{++last_id_});
            write_columns(out, last->columns());
            out.key("rowCount").value(std::uint64_t{last->rows()});
            out.close('}');
            last->set_document({});
            results_.emplace(last_id_, std::move(*last));
        } else {
            out.null();
        }
        out.close('}');
        forget_done();
        return out.take();
    });
}

void Studio::write_done(JsonWriter& out) const {
    out.key("statements").value(statements_);
    out.list("messages", messages_, [&](const std::string& message) { out.value(message); });
}

/// Once it was said, so that nobody takes it for that of a run that could not even begin.
void Studio::forget_done() {
    statements_ = 0;
    messages_.clear();
}

Studio::Answer Studio::done() {
    return guarded([&]() -> Answer {
        JsonWriter out;
        out.open('{');
        write_done(out);
        out.key("tables").raw(tables_json());
        out.close('}');
        forget_done();
        return out.take();
    });
}

Studio::Answer Studio::rows(std::uint32_t id, std::size_t begin, std::size_t count) {
    return guarded([&]() -> Answer {
        const auto found = results_.find(id);
        if (found == results_.end())
            return fail(ErrorCode::binding, "the result is not there any more", "run the query again");
        const QueryResult& result = found->second;
        begin = std::min(begin, result.rows());
        count = std::min({count, most_rows_at_once, result.rows() - begin});
        JsonWriter out;
        out.open('[');
        while (count > 0) {
            const DataChunk chunk = result.rows_at(begin, count);
            write_rows(out, chunk);
            begin += chunk.size;
            count -= chunk.size;
        }
        out.close(']');
        return out.take();
    });
}

} // namespace quarry

#include "engine/api/database.hpp"

#include "engine/api/guard.hpp"
#include "engine/bind/binder.hpp"
#include "engine/common/text.hpp"
#include "engine/exec/execute.hpp"
#include "engine/opt/rewrite.hpp"
#include "engine/sql/parser.hpp"
#include "engine/storage/file.hpp"
#include "engine/storage/table_file.hpp"

#include <algorithm>
#include <format>
#include <limits>
#include <mutex>
#include <utility>

namespace quarry {

namespace {

/// Keeps all rows.
class CollectSink : public exec::Sink {
  public:
    CollectSink(const std::vector<Type>& types, std::size_t most) : rows_(types), most_(most) {}

    Result<void> push(DataChunk chunk) override {
        if (rows_.rows() + chunk.selection.count() > most_) {
            return fail(ErrorCode::limit,
                        std::format("the result has more than {} rows and was stopped", most_),
                        "use LIMIT, or write the result to a table with CREATE TABLE AS");
        }
        rows_.append(chunk);
        return {};
    }
    [[nodiscard]] bool wants_more() const override { return true; }
    [[nodiscard]] const RowStore& rows() const { return rows_; }

  private:
    RowStore rows_;
    std::size_t most_;
};

/// For EXPLAIN ANALYZE, which counts the rows but does not show them.
class DiscardSink : public exec::Sink {
  public:
    Result<void> push(DataChunk /*chunk*/) override { return {}; }
    [[nodiscard]] bool wants_more() const override { return true; }
};

struct Runner {
    std::string_view text;
    Database& database;

    [[nodiscard]] Result<QueryResult> run(const sql::Statement& statement) const {
        return std::visit([this](const auto& node) { return execute(node); }, statement.node);
    }

    [[nodiscard]] Result<bind::PlanPtr> plan_of(const sql::Query& query) const {
        QUARRY_TRY(plan, bind::bind_query(query, text, database.catalogue()));
        return opt::rewrite(std::move(plan), database.options().rules);
    }

    /// Fills `steps` if they are wanted.
    [[nodiscard]] Result<void> run_plan(bind::Plan& plan, exec::Sink& sink,
                                        std::vector<TracedStep>* steps) const {
        exec::ExecuteOptions options{.vector_size = database.options().vector_size};
        if (steps == nullptr) {
            QUARRY_CHECK(bind::place_columns(plan));
            return exec::execute(plan, options, sink);
        }
        const std::vector<std::string> lines = lines_of(plan); // before the columns lose their numbers
        QUARRY_CHECK(bind::place_columns(plan));
        exec::Tracer tracer(plan);
        options.tracer = &tracer;
        QUARRY_CHECK(exec::execute(plan, options, sink));
        *steps = steps_of(lines, tracer.steps());
        return {};
    }

    [[nodiscard]] Result<storage::Table> rows_of(const sql::Query& query, std::size_t most,
                                                 std::vector<TracedStep>* steps = nullptr) const {
        QUARRY_TRY(plan, plan_of(query));
        std::vector<ColumnInfo> columns;
        columns.reserve(plan->columns.size());
        for (const bind::PlanColumn& column : plan->columns)
            columns.push_back({column.name, column.type});
        CollectSink sink(exec::types_of(plan->columns), most);
        QUARRY_CHECK(run_plan(*plan, sink, steps));
        return storage::Table{"",     std::move(columns), sink.rows().columns(), sink.rows().rows(), nullptr,
                              nullptr};
    }

    [[nodiscard]] Result<QueryResult> execute(const sql::QueryPtr& query) const {
        std::vector<TracedStep> steps;
        QUARRY_TRY(rows, rows_of(*query, database.options().max_result_rows,
                                 database.options().trace ? &steps : nullptr));
        QueryResult result(std::move(rows.columns), std::move(rows.data), rows.rows,
                           database.options().vector_size);
        result.set_steps(std::move(steps));
        return result;
    }

    static std::vector<std::string> lines_of(const bind::Plan& plan) {
        std::vector<std::string> lines;
        for (const bind::PlanLine& line : bind::PlanText(plan).lines(plan))
            lines.push_back(std::string(line.depth * 2, ' ') + line.text);
        return lines;
    }

    static std::vector<TracedStep> steps_of(const std::vector<std::string>& lines,
                                            const std::vector<exec::StepTrace>& traces) {
        std::vector<TracedStep> steps;
        steps.reserve(lines.size());
        for (std::size_t index = 0; index < lines.size(); ++index) {
            const std::size_t indent = lines[index].find_first_not_of(' ');
            steps.push_back({lines[index].substr(indent), indent / 2, traces[index]});
        }
        return steps;
    }

    [[nodiscard]] Result<QueryResult> execute(const sql::CreateTable& create) const {
        // Said before a long query runs and not after it.
        if (database.catalogue().find(create.name.text))
            return exists(create.name);
        auto table = std::make_shared<storage::Table>();
        if (create.query) {
            QUARRY_ASSIGN(*table, rows_of(*create.query, std::numeric_limits<std::size_t>::max()));
            for (std::size_t index = 0; index < table->columns.size(); ++index) {
                const auto same = [&](const ColumnInfo& other) {
                    return same_name(other.name, table->columns[index].name);
                };
                if (std::ranges::count_if(table->columns, same) > 1) {
                    return fail(
                        ErrorCode::binding,
                        std::format("the query has more than one column {}", table->columns[index].name),
                        "give the columns names with AS", create.query->where);
                }
            }
        } else {
            QUARRY_ASSIGN(table->columns, bind::bind_columns(create.columns));
            for (const ColumnInfo& column : table->columns)
                table->data.push_back(std::make_shared<Column>(column.type));
        }
        table->name = create.name.text;
        storage::collect_statistics(*table);
        // Everything that needs memory comes first, so there is no table after an error.
        QueryResult result(create.query
                               ? std::format("table {} created with {} rows", create.name.text, table->rows)
                               : std::format("table {} created", create.name.text));
        if (auto created = database.create(std::move(table)); !created) {
            if (created.error().code == ErrorCode::binding)
                return exists(create.name);
            return std::unexpected(std::move(created.error()));
        }
        return result;
    }

    [[nodiscard]] Result<QueryResult> execute(const sql::DropTable& drop) const {
        if (!drop.if_exists)
            QUARRY_CHECK(bind::find_table(drop.name, database.catalogue()));
        QueryResult dropped(std::format("table {} dropped", drop.name.text));
        QueryResult missing(std::format("table {} did not exist", drop.name.text));
        return database.drop(drop.name.text) ? std::move(dropped) : std::move(missing);
    }

    [[nodiscard]] Result<QueryResult> execute(const sql::CopyFrom& copy) const {
        QUARRY_TRY_CONST(table, bind::find_table(copy.table, database.catalogue()));
        auto content = storage::read_file(copy.path);
        if (!content) {
            content.error().where = copy.path_where;
            return std::unexpected(std::move(content.error()));
        }
        const storage::CsvShape shape{copy.delimiter, copy.header, table->columns, 0, {}};
        auto loaded = storage::load_csv(*content, shape, table->name);
        if (!loaded) {
            loaded.error().where = copy.path_where;
            return std::unexpected(std::move(loaded.error()));
        }
        const storage::CsvLoad& load = *loaded;
        if (!load.bad.empty()) {
            return fail(ErrorCode::conversion,
                        std::format("{} of {} rows do not fit, and nothing was loaded. The first: {}",
                                    load.bad.size(), load.bad.size() + load.table->rows,
                                    load.bad[0].to_string()),
                        "change the types of the table, or load the file without these rows with quarry load "
                        "--skip-bad",
                        copy.path_where);
        }
        QueryResult result(std::format("{} rows loaded into {}", load.table->rows, table->name));
        QUARRY_CHECK(database.append(*load.table));
        return result;
    }

    [[nodiscard]] Result<QueryResult> execute(const sql::Explain& explain) const {
        if (explain.analyze) {
            std::vector<TracedStep> steps;
            QUARRY_TRY_CONST(plan, plan_of(*explain.query));
            DiscardSink sink;
            QUARRY_CHECK(run_plan(*plan, sink, &steps));
            return table_of(std::move(steps));
        }
        QUARRY_TRY_CONST(plan, plan_of(*explain.query));
        const auto column = std::make_shared<Column>(Type{TypeId::varchar});
        for (const std::string& line : lines_of(*plan))
            column->append_value(std::string_view(line));
        const std::size_t rows = column->size();
        return QueryResult({{"plan", column->type()}}, {column}, rows, database.options().vector_size);
    }

    /// One row for each step. The counters of files are null for all other steps.
    [[nodiscard]] QueryResult table_of(std::vector<TracedStep> steps) const {
        const Type bigint{TypeId::bigint};
        const std::vector<ColumnInfo> columns = {{"plan", Type{TypeId::varchar}},
                                                 {"rows", bigint},
                                                 {"milliseconds", Type::decimal(18, 3)},
                                                 {"chunks", bigint},
                                                 {"groups_read", bigint},
                                                 {"groups_skipped", bigint},
                                                 {"segments_read", bigint},
                                                 {"segments_skipped", bigint},
                                                 {"bytes_read", bigint}};
        std::vector<std::shared_ptr<Column>> data;
        data.reserve(columns.size());
        for (const ColumnInfo& column : columns)
            data.push_back(std::make_shared<Column>(column.type));
        for (const TracedStep& step : steps) {
            const std::string line = std::string(step.depth * 2, ' ') + step.text;
            data[0]->append_value(std::string_view(line));
            data[1]->append_value(static_cast<std::int64_t>(step.trace.rows));
            data[2]->append_value(std::int64_t{step.trace.time.count() / 1'000});
            data[3]->append_value(static_cast<std::int64_t>(step.trace.chunks));
            const auto& file = step.trace.file;
            if (!file) {
                for (std::size_t index = 4; index < data.size(); ++index)
                    data[index]->append_null();
                continue;
            }
            data[4]->append_value(static_cast<std::int64_t>(file->groups_read));
            data[5]->append_value(static_cast<std::int64_t>(file->groups_skipped));
            data[6]->append_value(static_cast<std::int64_t>(file->segments_read));
            data[7]->append_value(static_cast<std::int64_t>(file->segments_skipped));
            data[8]->append_value(static_cast<std::int64_t>(file->bytes_read));
        }
        QueryResult result(columns, {data.begin(), data.end()}, steps.size(), database.options().vector_size);
        result.set_steps(std::move(steps));
        return result;
    }

    static std::unexpected<Error> exists(const sql::Name& name) {
        return fail(ErrorCode::binding, std::format("there is a table {} already", name.text),
                    "use DROP TABLE first", name.where);
    }
};

} // namespace

std::optional<DataChunk> QueryResult::next() {
    if (given_ >= rows_)
        return std::nullopt;
    DataChunk chunk;
    chunk.size = std::min(chunk_size_, rows_ - given_);
    chunk.selection = SelectionVector::all(chunk.size);
    chunk.columns.reserve(data_.size());
    for (const auto& column : data_)
        chunk.columns.push_back(Column::slice(column, given_, chunk.size));
    given_ += chunk.size;
    return chunk;
}

struct Database::State {
    Options options;
    std::mutex mutex; // for everything below
    storage::Catalogue catalogue;
    std::string path;
    /// The end of the file as this database has read or written it, or empty if there
    /// was no file. It has the checksum of the list of tables, so it changes with them.
    std::string mark;
    bool changed = false;
    /// The tables of the last save, in the order of the file, until their rows are read
    /// from there. Empty if that has worked.
    std::vector<storage::TablePtr> saved;

    // These need the lock.
    [[nodiscard]] Result<void> write(const std::string& to, const std::string& expected);
    void read_from_file();
};

namespace {

std::string make_mark(std::uint64_t size, std::string_view end) {
    return std::format("{}:", size) + std::string(end);
}

Result<std::string> mark_of(const storage::ByteSource& source) {
    const std::uint64_t size = std::min<std::uint64_t>(source.size(), storage::trailer_size);
    QUARRY_TRY_CONST(end, source.read(source.size() - size, size));
    return make_mark(source.size(), end);
}
/// Empty if there is no file.
Result<std::string> mark_of(const std::string& path) {
    if (!storage::file_exists(path))
        return std::string();
    QUARRY_TRY_CONST(source, storage::open_file(path));
    return mark_of(*source);
}

/// Knows the mark of a file that is being written, so nobody has to read it.
class MarkSink : public storage::ByteSink {
  public:
    explicit MarkSink(storage::ByteSink& next) : next_(next) {}

    Result<void> write(std::string_view bytes) override {
        size_ += bytes.size();
        end_ += bytes.substr(bytes.size() - std::min(bytes.size(), storage::trailer_size));
        end_.erase(0, end_.size() - std::min(end_.size(), storage::trailer_size));
        return next_.write(bytes);
    }
    [[nodiscard]] std::string mark() const { return make_mark(size_, end_); }

  private:
    storage::ByteSink& next_;
    std::uint64_t size_ = 0;
    std::string end_;
};

} // namespace

Result<void> Database::State::write(const std::string& to, const std::string& expected) {
    QUARRY_TRY_CONST(file, storage::AtomicFile::create(to));
    // From here on no other program of this kind can write it.
    QUARRY_TRY_CONST(now, mark_of(to));
    if (now != expected) {
        return fail(ErrorCode::file,
                    expected.empty() ? std::format("{} exists already", to)
                                     : std::format("{} was changed by another program", to),
                    expected.empty() ? "" : "nothing was written; save under another name with .save FILE");
    }
    std::vector<storage::TablePtr> tables = catalogue.tables();
    MarkSink sink(*file);
    storage::TableWriter writer(sink);
    for (const storage::TablePtr& table : tables)
        QUARRY_CHECK(writer.write(*table));
    QUARRY_CHECK(writer.finish());
    std::string new_mark = sink.mark();
    std::string new_path = to;
    QUARRY_CHECK(file->commit());
    // The tables are saved, whatever comes now. Nothing here can fail.
    changed = false;
    path = std::move(new_path);
    mark = std::move(new_mark);
    saved = std::move(tables);
    read_from_file();
    return {};
}

/// After a save the rows are read from the file, and their memory is free. If the file
/// cannot be opened, the tables stay as they are, which gives the same answers, and the
/// next access tries it again.
void Database::State::read_from_file() {
    if (saved.empty())
        return;
    const auto done = guarded([this]() -> Result<void> {
        QUARRY_TRY_CONST(source, storage::open_file(path));
        QUARRY_TRY_CONST(now, mark_of(*source));
        if (now != mark) { // somebody else has written it since then
            saved.clear();
            return {};
        }
        QUARRY_TRY_CONST(tables, storage::open_tables(source));
        for (std::size_t index = 0; index < tables.size(); ++index) {
            // Not those that have changed since then.
            if (catalogue.find(tables[index]->name) == saved[index])
                catalogue.put(tables[index]);
        }
        saved.clear();
        return {};
    });
    static_cast<void>(done);
}

Result<Database> Database::open(const std::string& path, Options options) {
    return guarded([&]() -> Result<Database> {
        Database database(options);
        State& state = *database.state_;
        state.path = path;
        if (!storage::file_exists(path))
            return database;
        QUARRY_TRY_CONST(source, storage::open_file(path));
        QUARRY_ASSIGN(state.mark, mark_of(*source));
        QUARRY_TRY_CONST(tables, storage::open_tables(source));
        for (const storage::TablePtr& table : tables)
            state.catalogue.put(table);
        return database;
    });
}

Result<void> Database::save() {
    const std::scoped_lock lock(state_->mutex);
    return guarded([this]() -> Result<void> {
        state_->read_from_file();
        if (state_->path.empty() || !state_->changed)
            return {};
        return state_->write(std::string(state_->path), std::string(state_->mark));
    });
}

Result<void> Database::save_as(const std::string& path) {
    const std::scoped_lock lock(state_->mutex);
    return guarded([&] { return state_->write(path, ""); });
}

std::string Database::path() const {
    const std::scoped_lock lock(state_->mutex);
    return state_->path;
}

Database::Database(Options options) : state_(std::make_shared<State>()) {
    options.vector_size = std::clamp<std::size_t>(options.vector_size, 1, default_vector_size);
    state_->options = options;
}

const Options& Database::options() const { return state_->options; }

storage::Catalogue Database::catalogue() const {
    const std::scoped_lock lock(state_->mutex);
    state_->read_from_file();
    return state_->catalogue;
}

Result<void> Database::create(storage::TablePtr table) {
    const std::scoped_lock lock(state_->mutex);
    return guarded([&]() -> Result<void> {
        if (state_->catalogue.find(table->name)) {
            return fail(ErrorCode::binding, std::format("there is a table {} already", table->name),
                        "use DROP TABLE first");
        }
        state_->catalogue.put(std::move(table));
        state_->changed = true;
        return {};
    });
}

Result<void> Database::append(const storage::Table& rows) {
    const std::scoped_lock lock(state_->mutex);
    return guarded([&]() -> Result<void> {
        const storage::TablePtr table = state_->catalogue.find(rows.name);
        if (!table || table->columns != rows.columns) {
            return fail(ErrorCode::binding,
                        std::format("the table {} has changed in the meantime", rows.name));
        }
        QUARRY_TRY(longer, storage::append(table, rows));
        state_->catalogue.put(std::move(longer));
        state_->changed = true;
        return {};
    });
}

bool Database::drop(std::string_view name) {
    const std::scoped_lock lock(state_->mutex);
    const bool removed = state_->catalogue.remove(name);
    state_->changed = state_->changed || removed;
    return removed;
}

Result<QueryResult> Connection::query(std::string_view text) {
    return guarded([&]() -> Result<QueryResult> {
        QUARRY_TRY_CONST(statement, sql::parse_one(text));
        return Runner{text, database_}.run(statement);
    });
}

Result<void> Connection::run(std::string_view text, const std::function<void(QueryResult)>& each) {
    QUARRY_TRY_CONST(statements, guarded([&] { return sql::parse(text); }));
    for (const sql::Statement& statement : statements) {
        QUARRY_TRY(result, guarded([&] { return Runner{text, database_}.run(statement); }));
        each(std::move(result));
    }
    return {};
}

} // namespace quarry

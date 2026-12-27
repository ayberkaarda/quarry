#include "engine/api/database.hpp"

#include "engine/api/plan_json.hpp"
#include "engine/bind/binder.hpp"
#include "engine/common/guard.hpp"
#include "engine/common/text.hpp"
#include "engine/exec/collect.hpp"
#include "engine/exec/evaluate.hpp"
#include "engine/exec/execute.hpp"
#include "engine/opt/optimiser.hpp"
#include "engine/sql/parser.hpp"
#include "engine/storage/file.hpp"
#include "engine/storage/table_file.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <limits>
#include <mutex>
#include <utility>

namespace quarry {

namespace {

struct Runner {
    std::string_view text;
    Database& database;
    const Options& options;
    const std::vector<std::string>& join_orders;
    CancelToken cancel;

    [[nodiscard]] Result<QueryResult> run(const sql::Statement& statement) const {
        return std::visit([this](const auto& node) { return execute(node); }, statement.node);
    }

    [[nodiscard]] WorkOptions work() const { return {&database.workers(), cancel}; }

    [[nodiscard]] opt::Settings settings(bool explain) const {
        return {options.rules, options.statistics, join_orders, explain, cancel};
    }

    [[nodiscard]] Result<opt::Optimised> plan_of(const sql::Query& query, bool explain) const {
        QUARRY_TRY(plan, bind::bind_query(query, text, database.catalogue()));
        return opt::optimise(std::move(plan), settings(explain),
                             [](const bind::Expression& expression, const DataChunk& chunk) {
                                 return exec::evaluate(expression, chunk, chunk.selection);
                             });
    }

    /// Fills `trace` if it is wanted.
    [[nodiscard]] Result<void> run_plan(bind::Plan& plan, exec::Stage& stage, exec::QueryTrace* trace) const {
        exec::ExecuteOptions execution{.vector_size = options.vector_size,
                                       .morsel_rows = options.morsel_rows,
                                       .workers = &database.workers(),
                                       .memory_limit = options.memory_limit,
                                       .spill_files = options.spill_files,
                                       .cancel = cancel,
                                       .worker_memory = options.worker_memory};
        QUARRY_CHECK(bind::place_columns(plan));
        if (trace == nullptr)
            return exec::execute(plan, execution, stage);
        exec::Tracer tracer(plan);
        execution.tracer = &tracer;
        QUARRY_CHECK(exec::execute(plan, execution, stage));
        *trace = tracer.take();
        return {};
    }

    [[nodiscard]] Result<storage::Table> rows_of(const sql::Query& query, std::size_t most,
                                                 std::vector<TracedStep>* steps = nullptr,
                                                 std::string* document = nullptr) const {
        const bool traced = steps != nullptr || document != nullptr;
        QUARRY_TRY_CONST(optimised, plan_of(query, traced));
        const bind::PlanPtr& plan = optimised.plan;
        std::vector<ColumnInfo> columns;
        columns.reserve(plan->columns.size());
        for (const bind::PlanColumn& column : plan->columns)
            columns.push_back({column.name, column.type});
        exec::CollectStage stage(exec::types_of(plan->columns), most, work());
        exec::QueryTrace trace;
        const auto begin = std::chrono::steady_clock::now();
        QUARRY_CHECK(run_plan(*plan, stage, traced ? &trace : nullptr));
        QUARRY_CHECK(stage.finish());
        if (document != nullptr)
            *document = document_of(query, optimised, &trace, std::chrono::steady_clock::now() - begin);
        if (steps != nullptr)
            *steps = steps_of(optimised, trace);
        return storage::Table{"", std::move(columns), stage.columns(), stage.rows(), nullptr, nullptr};
    }

    [[nodiscard]] Result<QueryResult> execute(const sql::QueryPtr& query) const {
        std::vector<TracedStep> steps;
        std::string document;
        QUARRY_TRY(rows, rows_of(*query, options.max_result_rows, options.trace ? &steps : nullptr,
                                 options.document ? &document : nullptr));
        QueryResult result(std::move(rows.columns), std::move(rows.data), rows.rows, options.vector_size);
        result.set_steps(std::move(steps));
        if (options.document)
            result.set_document(std::move(document));
        return result;
    }

    /// Without a trace the plan has not run.
    [[nodiscard]] std::string document_of(const sql::Query& query, const opt::Optimised& optimised,
                                          const exec::QueryTrace* trace,
                                          std::chrono::nanoseconds time) const {
        const opt::Settings used = settings(true);
        return plan_json({.query = text,
                          .syntax = query,
                          .settings = used,
                          .optimised = optimised,
                          .trace = trace,
                          .time = time,
                          .threads = database.workers().count(),
                          .memory_limit = options.memory_limit});
    }

    static std::vector<TracedStep> steps_of(const opt::Optimised& optimised,
                                            const exec::QueryTrace& trace) {
        const std::vector<std::uint64_t> left_out = rows_left_out(*optimised.plan, trace);
        std::vector<TracedStep> steps;
        steps.reserve(optimised.lines.size());
        for (std::size_t index = 0; index < optimised.lines.size(); ++index) {
            const bind::PlanLine& line = optimised.lines[index];
            steps.push_back({line.text, line.depth, optimised.estimates[index].rows, trace.steps[index],
                             left_out[index]});
        }
        return steps;
    }

    [[nodiscard]] Result<QueryResult> execute(const sql::CreateTable& create) const {
        // Said before a long query runs and not after it.
        if (database.catalogue().find(create.name.text))
            return exists(create.name);
        auto table = std::make_shared<storage::Table>();
        if (create.query) {
            QUARRY_CHECK(database.workers().wait_for_discarded(cancel));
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
        DiscardAtEnd unfinished(&database.workers(), table, storage::rough_bytes(*table));
        QUARRY_CHECK(storage::collect_statistics(*table, work()));
        // Everything that needs memory comes first, so there is no table after an error.
        QueryResult result(create.query
                               ? std::format("table {} created with {} rows", create.name.text, table->rows)
                               : std::format("table {} created", create.name.text));
        if (auto created = database.create(table); !created) {
            if (created.error().code == ErrorCode::binding)
                return exists(create.name);
            return std::unexpected(std::move(created.error()));
        }
        unfinished.keep();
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
        QUARRY_CHECK(database.workers().wait_for_discarded(cancel));
        auto content = storage::read_file(copy.path, work());
        if (!content) {
            content.error().where = copy.path_where;
            return std::unexpected(std::move(content.error()));
        }
        const DiscardAtEnd text_of_file(&database.workers(), *content, content->size());
        const storage::CsvShape shape{copy.delimiter, copy.header, table->columns, 0, {}};
        auto loaded = storage::load_csv(*content, shape, table->name, {.work = work()});
        if (!loaded) {
            loaded.error().where = copy.path_where;
            return std::unexpected(std::move(loaded.error()));
        }
        const storage::CsvLoad& load = *loaded;
        const DiscardAtEnd rows(&database.workers(), *loaded, content->size());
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
        QUARRY_CHECK(database.append(*load.table, cancel));
        return result;
    }

    [[nodiscard]] Result<QueryResult> execute(const sql::Explain& explain) const {
        QUARRY_TRY_CONST(optimised, plan_of(*explain.query, true));
        exec::QueryTrace trace;
        const auto begin = std::chrono::steady_clock::now();
        if (explain.analyze) {
            exec::DiscardStage stage;
            QUARRY_CHECK(run_plan(*optimised.plan, stage, &trace));
        }
        const std::chrono::nanoseconds time = std::chrono::steady_clock::now() - begin;
        const bool is_json = explain.output == sql::Explain::Output::json;
        std::string document;
        if (is_json || options.document)
            document = document_of(*explain.query, optimised, explain.analyze ? &trace : nullptr, time);
        QUARRY_TRY(result, explained(explain, optimised, trace, document));
        if (!document.empty())
            result.set_document(std::move(document));
        result.set_explained();
        return result;
    }

    [[nodiscard]] Result<QueryResult> explained(const sql::Explain& explain, const opt::Optimised& optimised,
                                                const exec::QueryTrace& trace,
                                                const std::string& document) const {
        if (explain.output == sql::Explain::Output::orders)
            return orders_of(optimised.decisions);
        if (explain.output == sql::Explain::Output::json) {
            const auto column = std::make_shared<Column>(Type{TypeId::varchar});
            column->append_value(std::string_view(document));
            return QueryResult({{"plan", column->type()}}, {column}, 1, options.vector_size);
        }
        return explain.analyze ? table_of(steps_of(optimised, trace)) : plan_table(optimised);
    }

    [[nodiscard]] QueryResult plan_table(const opt::Optimised& optimised) const {
        const auto plan = std::make_shared<Column>(Type{TypeId::varchar});
        const auto estimated = std::make_shared<Column>(Type{TypeId::bigint});
        for (std::size_t index = 0; index < optimised.lines.size(); ++index) {
            const bind::PlanLine& line = optimised.lines[index];
            plan->append_value(std::string_view(std::string(line.depth * 2, ' ') + line.text));
            estimated->append_value(whole_rows(optimised.estimates[index].rows));
        }
        for (const opt::JoinReport& joins : optimised.decisions.joins) {
            // Everything else is the usual way.
            if (joins.algorithm != name_of(opt::OrderAlgorithm::greedy))
                continue;
            plan->append_value(std::string_view(
                std::format("order of {} tables by {}", joins.relations.size(), joins.algorithm)));
            estimated->append_null();
        }
        const std::size_t rows = plan->size();
        return QueryResult({{"plan", plan->type()}, {"estimated_rows", estimated->type()}}, {plan, estimated},
                           rows, options.vector_size);
    }

    [[nodiscard]] QueryResult orders_of(const opt::Decisions& decisions) const {
        const Type varchar{TypeId::varchar};
        const std::vector<ColumnInfo> columns = {{"joins", Type{TypeId::bigint}},
                                                 {"join_order", varchar},
                                                 {"predicted_ms", Type::decimal(18, 3)},
                                                 {"most_rows", Type{TypeId::bigint}},
                                                 {"state", varchar},
                                                 {"reason", varchar}};
        std::vector<std::shared_ptr<Column>> data;
        data.reserve(columns.size());
        for (const ColumnInfo& column : columns)
            data.push_back(std::make_shared<Column>(column.type));
        for (std::size_t group = 0; group < decisions.joins.size(); ++group) {
            for (const opt::OrderReport& order : decisions.joins[group].orders) {
                data[0]->append_value(static_cast<std::int64_t>(group + 1));
                data[1]->append_value(std::string_view(order.order));
                data[2]->append_value(whole_rows(order.nanoseconds / 1'000));
                data[3]->append_value(whole_rows(order.most_rows));
                data[4]->append_value(std::string_view(order.chosen && order.written ? "chosen, as written"
                                                       : order.chosen                ? "chosen"
                                                       : order.written               ? "as written"
                                                                                     : ""));
                data[5]->append_value(std::string_view(order.reason));
            }
        }
        return QueryResult(columns, {data.begin(), data.end()}, data[0]->size(), options.vector_size);
    }

    static std::int64_t whole_rows(double rows) { return std::llround(std::min(rows, 1e18)); }

    /// One row for each step. The counters of files and of memory are null for all steps without them.
    [[nodiscard]] QueryResult table_of(std::vector<TracedStep> steps) const {
        const Type bigint{TypeId::bigint};
        const std::vector<ColumnInfo> columns = {{"plan", Type{TypeId::varchar}},
                                                 {"rows", bigint},
                                                 {"estimated_rows", bigint},
                                                 {"q_error", Type::decimal(18, 1)},
                                                 {"milliseconds", Type::decimal(18, 3)},
                                                 {"chunks", bigint},
                                                 {"groups_read", bigint},
                                                 {"groups_skipped", bigint},
                                                 {"segments_read", bigint},
                                                 {"segments_skipped", bigint},
                                                 {"bytes_read", bigint},
                                                 {"workers", bigint},
                                                 {"memory_bytes", bigint},
                                                 {"spilled_bytes", bigint},
                                                 {"partitions", bigint},
                                                 {"spilled_partitions", bigint}};
        std::vector<std::shared_ptr<Column>> data;
        data.reserve(columns.size());
        for (const ColumnInfo& column : columns)
            data.push_back(std::make_shared<Column>(column.type));
        for (const TracedStep& step : steps) {
            const std::string line = std::string(step.depth * 2, ' ') + step.text;
            data[0]->append_value(std::string_view(line));
            data[1]->append_value(static_cast<std::int64_t>(step.trace.rows));
            data[2]->append_value(whole_rows(step.estimated_rows));
            const auto actual = static_cast<double>(step.trace.rows + step.left_out);
            data[3]->append_value(whole_rows(10 * q_error(step.estimated_rows, actual)));
            data[4]->append_value(std::int64_t{step.trace.time.count() / 1'000});
            data[5]->append_value(static_cast<std::int64_t>(step.trace.chunks));
            const auto put = [&](std::size_t column, bool known, std::uint64_t value) {
                if (known)
                    data[column]->append_value(static_cast<std::int64_t>(value));
                else
                    data[column]->append_null();
            };
            const bool reads = step.trace.file.has_value();
            const exec::FileTrace file = step.trace.file.value_or(exec::FileTrace());
            put(6, reads, file.groups_read);
            put(7, reads, file.groups_skipped);
            put(8, reads, file.segments_read);
            put(9, reads, file.segments_skipped);
            put(10, reads, file.bytes_read);
            put(11, true, step.trace.workers);
            const bool keeps = step.trace.memory.has_value();
            const exec::MemoryTrace memory = step.trace.memory.value_or(exec::MemoryTrace());
            put(12, keeps, memory.peak);
            put(13, keeps, memory.spilled);
            put(14, keeps, memory.partitions);
            put(15, keeps, memory.spilled_partitions);
        }
        QueryResult result(columns, {data.begin(), data.end()}, steps.size(), options.vector_size);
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
    DataChunk chunk = rows_at(given_, chunk_size_);
    given_ += chunk.size;
    return chunk;
}

DataChunk QueryResult::rows_at(std::size_t begin, std::size_t count) const {
    begin = std::min(begin, rows_);
    DataChunk chunk;
    chunk.size = std::min({count, chunk_size_, rows_ - begin});
    chunk.selection = SelectionVector::all(chunk.size);
    chunk.columns.reserve(data_.size());
    for (const auto& column : data_)
        chunk.columns.push_back(Column::slice(column, begin, chunk.size));
    return chunk;
}

struct Database::State {
    explicit State(Options chosen) : options(std::move(chosen)), workers(options.threads) {}

    Options options;
    Workers workers;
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
    [[nodiscard]] Result<void> write(const std::string& to, const std::string& expected,
                                     const CancelToken& cancel);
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

Result<void> Database::State::write(const std::string& to, const std::string& expected,
                                    const CancelToken& cancel) {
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
    storage::TableWriter writer(sink, {&workers, cancel});
    std::string new_mark;
    std::string new_path = to;
    auto done = [&]() -> Result<void> {
        for (const storage::TablePtr& table : tables)
            QUARRY_CHECK(writer.write(*table));
        QUARRY_CHECK(writer.finish());
        new_mark = sink.mark();
        return file->commit(cancel);
    }();
    if (!done && done.error().code == ErrorCode::cancelled) {
        return fail(ErrorCode::cancelled, "the save was cancelled",
                    "the file is as it was before, and the next save writes all changes");
    }
    QUARRY_CHECK(std::move(done));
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
        std::uint64_t bytes = 0;
        for (const storage::TablePtr& table : saved)
            bytes += storage::rough_bytes(*table);
        workers.discard(std::exchange(saved, {}), bytes);
        return {};
    });
    static_cast<void>(done);
}

Result<Database> Database::open(const std::string& path, Options options) {
    return guarded([&]() -> Result<Database> {
        Database database(std::move(options));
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

// A token needs memory too.
Result<void> Database::save() {
    return guarded([this] { return save(CancelToken()); });
}
Result<void> Database::save_as(const std::string& path) {
    return guarded([&] { return save_as(path, CancelToken()); });
}

Result<void> Database::save(const CancelToken& cancel) {
    const std::scoped_lock lock(state_->mutex);
    return guarded([&]() -> Result<void> {
        state_->read_from_file();
        if (state_->path.empty() || !state_->changed)
            return {};
        return state_->write(std::string(state_->path), std::string(state_->mark), cancel);
    });
}

Result<void> Database::save_as(const std::string& path, const CancelToken& cancel) {
    const std::scoped_lock lock(state_->mutex);
    return guarded([&] { return state_->write(path, "", cancel); });
}

std::string Database::path() const {
    const std::scoped_lock lock(state_->mutex);
    return state_->path;
}

Database::Database(Options options) {
    options.vector_size = std::clamp<std::size_t>(options.vector_size, 1, default_vector_size);
    if (options.spill_files == nullptr && storage::SpillFiles::are_possible())
        options.spill_files = storage::SpillFiles::in_folder(options.spill_folder);
    state_ = std::make_shared<State>(std::move(options));
}

const Options& Database::options() const { return state_->options; }

Workers& Database::workers() const { return state_->workers; }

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

Result<void> Database::replace(const std::vector<storage::TablePtr>& tables) {
    const std::scoped_lock lock(state_->mutex);
    return guarded([&]() -> Result<void> {
        storage::Catalogue all = state_->catalogue;
        for (const storage::TablePtr& table : tables)
            all.put(table);
        std::swap(state_->catalogue, all);
        state_->changed = true;
        return {};
    });
}

Result<void> Database::append(const storage::Table& rows, const CancelToken& cancel) {
    const std::scoped_lock lock(state_->mutex);
    return guarded([&]() -> Result<void> {
        storage::TablePtr table = state_->catalogue.find(rows.name);
        if (!table || table->columns != rows.columns) {
            return fail(ErrorCode::binding,
                        std::format("the table {} has changed in the meantime", rows.name));
        }
        QUARRY_TRY(longer, storage::append(table, rows, {&state_->workers, cancel}));
        state_->catalogue.put(std::move(longer));
        state_->changed = true;
        const std::uint64_t bytes = storage::rough_bytes(*table);
        state_->workers.discard(std::move(table), bytes);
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
        return Runner{text, database_, options_, join_orders_, cancel_ ? *cancel_ : CancelToken()}.run(
            statement);
    });
}

Result<std::string> Connection::plan(std::string_view text) {
    return guarded([&]() -> Result<std::string> {
        QUARRY_TRY_CONST(statement, sql::parse_one(text));
        const auto* query = std::get_if<sql::QueryPtr>(&statement.node);
        if (const auto* explain = std::get_if<sql::Explain>(&statement.node))
            query = &explain->query;
        if (query == nullptr)
            return fail(ErrorCode::unsupported, "only a query has a plan");
        const Runner runner{text, database_, options_, join_orders_, cancel_ ? *cancel_ : CancelToken()};
        QUARRY_TRY_CONST(optimised, runner.plan_of(**query, true));
        return runner.document_of(**query, optimised, nullptr, {});
    });
}

Result<void> Connection::run(std::string_view text, const std::function<void(QueryResult)>& each) {
    QUARRY_TRY_CONST(statements, guarded([&] { return sql::parse(text); }));
    for (const sql::Statement& statement : statements) {
        QUARRY_TRY(result, guarded([&] {
                       return Runner{text, database_, options_, join_orders_,
                                     cancel_ ? *cancel_ : CancelToken()}
                           .run(statement);
                   }));
        each(std::move(result));
    }
    return {};
}

} // namespace quarry

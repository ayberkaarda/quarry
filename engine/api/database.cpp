#include "engine/api/database.hpp"

#include "engine/bind/binder.hpp"
#include "engine/common/text.hpp"
#include "engine/exec/execute.hpp"
#include "engine/opt/rewrite.hpp"
#include "engine/sql/parser.hpp"
#include "engine/storage/file.hpp"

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
    CollectSink(const std::vector<ColumnInfo>& columns, std::size_t most) : most_(most) {
        for (const ColumnInfo& column : columns)
            columns_.push_back(std::make_shared<Column>(column.type));
    }

    Result<bool> push(DataChunk chunk) override {
        rows_ += chunk.selection.count();
        if (rows_ > most_) {
            return fail(ErrorCode::limit,
                        std::format("the result has more than {} rows and was stopped", most_),
                        "use LIMIT, or write the result to a table with CREATE TABLE AS");
        }
        for (std::size_t index = 0; index < columns_.size(); ++index) {
            columns_[index]->append(chunk.columns[index], chunk.selection);
        }
        return true;
    }
    [[nodiscard]] std::vector<std::shared_ptr<const Column>> columns() const {
        return {columns_.begin(), columns_.end()};
    }
    [[nodiscard]] std::size_t rows() const { return rows_; }

  private:
    std::vector<std::shared_ptr<Column>> columns_;
    std::size_t rows_ = 0;
    std::size_t most_;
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

    [[nodiscard]] Result<storage::Table> rows_of(const sql::Query& query, std::size_t most) const {
        QUARRY_TRY(plan, plan_of(query));
        QUARRY_CHECK(bind::place_columns(*plan));
        std::vector<ColumnInfo> columns;
        columns.reserve(plan->columns.size());
        for (const bind::PlanColumn& column : plan->columns)
            columns.push_back({column.name, column.type});
        CollectSink sink(columns, most);
        const exec::ExecuteOptions options{
            std::clamp<std::size_t>(database.options().vector_size, 1, default_vector_size)};
        QUARRY_CHECK(exec::execute(*plan, options, sink));
        return storage::Table{"", std::move(columns), sink.columns(), sink.rows()};
    }

    [[nodiscard]] Result<QueryResult> execute(const sql::QueryPtr& query) const {
        QUARRY_TRY(rows, rows_of(*query, database.options().max_result_rows));
        return QueryResult(std::move(rows.columns), std::move(rows.data), rows.rows,
                           database.options().vector_size);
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
        const std::size_t rows = table->rows;
        if (!database.create(std::move(table)))
            return exists(create.name);
        return QueryResult(create.query ? std::format("table {} created with {} rows", create.name.text, rows)
                                        : std::format("table {} created", create.name.text));
    }

    [[nodiscard]] Result<QueryResult> execute(const sql::DropTable& drop) const {
        if (!drop.if_exists)
            QUARRY_CHECK(bind::find_table(drop.name, database.catalogue()));
        const bool dropped = database.drop(drop.name.text);
        return QueryResult(std::format("table {} {}", drop.name.text, dropped ? "dropped" : "did not exist"));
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
        QUARRY_CHECK(database.append(*load.table));
        return QueryResult(std::format("{} rows loaded into {}", load.table->rows, table->name));
    }

    [[nodiscard]] Result<QueryResult> execute(const sql::Explain& explain) const {
        if (explain.analyze) {
            return fail(ErrorCode::unsupported, "EXPLAIN ANALYZE is not supported yet",
                        "EXPLAIN shows the plan without running it");
        }
        QUARRY_TRY_CONST(plan, plan_of(*explain.query));
        const auto column = std::make_shared<Column>(Type{TypeId::varchar});
        for (const std::string& line : bind::describe(*plan))
            column->append_value(std::string_view(line));
        const std::size_t rows = column->size();
        return QueryResult({{"plan", column->type()}}, {column}, rows, database.options().vector_size);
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
    std::mutex mutex; // for the catalogue
    storage::Catalogue catalogue;
};

Database::Database(Options options) : state_(std::make_shared<State>()) {
    options.vector_size = std::clamp<std::size_t>(options.vector_size, 1, default_vector_size);
    state_->options = options;
}

const Options& Database::options() const { return state_->options; }

storage::Catalogue Database::catalogue() const {
    const std::scoped_lock lock(state_->mutex);
    return state_->catalogue;
}

Result<void> Database::create(storage::TablePtr table) {
    const std::scoped_lock lock(state_->mutex);
    if (state_->catalogue.find(table->name)) {
        return fail(ErrorCode::binding, std::format("there is a table {} already", table->name),
                    "use DROP TABLE first");
    }
    state_->catalogue.put(std::move(table));
    return {};
}

Result<void> Database::append(const storage::Table& rows) {
    const std::scoped_lock lock(state_->mutex);
    const storage::TablePtr table = state_->catalogue.find(rows.name);
    if (!table || table->columns != rows.columns) {
        return fail(ErrorCode::binding, std::format("the table {} has changed in the meantime", rows.name));
    }
    state_->catalogue.put(storage::append(table, rows));
    return {};
}

bool Database::drop(std::string_view name) {
    const std::scoped_lock lock(state_->mutex);
    return state_->catalogue.remove(name);
}

Result<QueryResult> Connection::query(std::string_view text) {
    QUARRY_TRY_CONST(statement, sql::parse_one(text));
    return Runner{text, database_}.run(statement);
}

Result<void> Connection::run(std::string_view text, const std::function<void(QueryResult)>& each) {
    QUARRY_TRY_CONST(statements, sql::parse(text));
    for (const sql::Statement& statement : statements) {
        QUARRY_TRY(result, Runner{text, database_}.run(statement));
        each(std::move(result));
    }
    return {};
}

} // namespace quarry

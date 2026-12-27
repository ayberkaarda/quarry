#pragma once

#include "engine/common/cancel.hpp"
#include "engine/common/column.hpp"
#include "engine/common/error.hpp"
#include "engine/common/types.hpp"
#include "engine/common/workers.hpp"
#include "engine/exec/trace.hpp"
#include "engine/opt/optimiser.hpp"
#include "engine/storage/catalogue.hpp"
#include "engine/storage/csv.hpp"
#include "engine/storage/spill.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/// The way into the engine. Errors are values, also if there is not enough memory for a
/// statement or a save: then everything is as it was before.
namespace quarry {

struct Options {
    /// Rows in a chunk, 1 to 2,048. It never changes a result.
    std::size_t vector_size = default_vector_size;
    /// A query with more rows is stopped with an error.
    std::size_t max_result_rows = 1'000'000;
    /// What may be changed in a plan to make it faster. It never changes a result.
    opt::Rules rules{};
    /// What the optimiser may know about the tables. For tests: it never changes a result.
    opt::StatisticsUse statistics = opt::StatisticsUse::real;
    /// Threads that work on a statement at the same time. 0 means as many as the processor has.
    /// It never changes a result.
    std::size_t threads = 0;
    /// The memory in bytes that the joins, aggregates and sorts of one query may use together. What has no
    /// room goes to files. 0 is no limit. It never changes a result, but a query can fail.
    std::uint64_t memory_limit = 0;
    /// Where these files go. Empty means the folder of the system for temporary files.
    std::string spill_folder{};
    /// For tests: files that somebody else makes, instead of `spill_folder`.
    std::shared_ptr<storage::SpillFiles> spill_files{};
    /// For tests: how many rows of a table in memory a worker takes at once. 0 is the usual number.
    std::size_t morsel_rows = 0;
    /// For tests: with a limit, how much of the memory of an operator is worth a thread. 0 is the usual
    /// number.
    std::uint64_t worker_memory = 0;
    /// Measure the steps of every query, for QueryResult::steps().
    bool trace = false;
    /// Measure them too, and write down every decision, for QueryResult::document().
    bool document = false;
};

/// A step of a plan and what it has done.
struct TracedStep {
    std::string text;      // as in EXPLAIN, without the indent
    std::size_t depth = 0; // the inputs of a step follow it and are one deeper
    double estimated_rows = 1;
    exec::StepTrace trace;
    std::uint64_t left_out = 0; // rows that a LIMIT has taken away before this step
};

/// The rows of a query, handed out in chunks.
class QueryResult {
  public:
    QueryResult() = default;
    explicit QueryResult(std::string message) : message_(std::move(message)) {}
    QueryResult(std::vector<ColumnInfo> columns, std::vector<std::shared_ptr<const Column>> data,
                std::size_t rows, std::size_t chunk_size)
        : has_rows_(true), columns_(std::move(columns)), data_(std::move(data)), rows_(rows),
          chunk_size_(chunk_size) {}

    /// False for a statement that only changes something. Then there is a message.
    [[nodiscard]] bool has_rows() const { return has_rows_; }
    [[nodiscard]] const std::string& message() const { return message_; }
    [[nodiscard]] const std::vector<ColumnInfo>& columns() const { return columns_; }
    [[nodiscard]] std::size_t rows() const { return rows_; }
    /// The plan as JSON, if Options::document is set, and for EXPLAIN (FORMAT JSON), where it is also the
    /// only value of the only row. For EXPLAIN it is the plan of the explained query.
    /// schema/plan.schema.json describes it.
    [[nodiscard]] const std::optional<std::string>& document() const { return document_; }
    void set_document(std::string document) { document_ = std::move(document); }
    /// Whether the rows are about a query, and not its own.
    [[nodiscard]] bool is_explained() const { return is_explained_; }
    void set_explained() { is_explained_ = true; }
    /// The steps of the query, if Options::trace is set, and of EXPLAIN ANALYZE.
    [[nodiscard]] const std::vector<TracedStep>& steps() const { return steps_; }
    void set_steps(std::vector<TracedStep> steps) { steps_ = std::move(steps); }

    /// The next rows, all of them selected, or nothing at the end.
    [[nodiscard]] std::optional<DataChunk> next();
    /// Rows from `begin` on, all of them selected, at most `count` and not more than a chunk has.
    [[nodiscard]] DataChunk rows_at(std::size_t begin, std::size_t count) const;

  private:
    bool has_rows_ = false;
    std::string message_;
    std::vector<ColumnInfo> columns_;
    std::vector<std::shared_ptr<const Column>> data_;
    std::size_t rows_ = 0;
    std::size_t chunk_size_ = default_vector_size;
    std::size_t given_ = 0;
    std::vector<TracedStep> steps_;
    std::optional<std::string> document_;
    bool is_explained_ = false;
};

/// Tables in memory, or in a file that `save` writes. Copies are the same database, and
/// may be used from several threads.
class Database {
  public:
    explicit Database(Options options = {});
    /// The tables of a `.qry` file. If there is none, `save` creates it.
    [[nodiscard]] static Result<Database> open(const std::string& path, Options options = {});

    /// Writes all tables to the file if something has changed since the last time.
    /// Without a file it does nothing. If it fails, the file is as it was before, and
    /// the changes stay in memory. Refuses if somebody else has changed the file. If it
    /// succeeds, the file is complete, and the rows are read from it from then on; when
    /// it cannot be opened, they stay in memory until an access can open it. A token stops it like
    /// any other error, or comes too late.
    [[nodiscard]] Result<void> save();
    [[nodiscard]] Result<void> save(const CancelToken& cancel);
    /// Writes all tables to a new file, which is the file of the database from then on.
    [[nodiscard]] Result<void> save_as(const std::string& path);
    [[nodiscard]] Result<void> save_as(const std::string& path, const CancelToken& cancel);
    /// The path of the file, or empty.
    [[nodiscard]] std::string path() const;

    [[nodiscard]] const Options& options() const;
    /// The threads that all connections share.
    [[nodiscard]] Workers& workers() const;
    /// The tables as they are now. Later changes do not reach them.
    [[nodiscard]] storage::Catalogue catalogue() const;
    /// Fails if there is such a table already.
    [[nodiscard]] Result<void> create(storage::TablePtr table);
    /// Adds tables that take the place of others with the same names. After an error all is as before.
    [[nodiscard]] Result<void> replace(const std::vector<storage::TablePtr>& tables);
    /// Adds rows to a table with the same columns.
    [[nodiscard]] Result<void> append(const storage::Table& rows, const CancelToken& cancel = {});
    [[nodiscard]] bool drop(std::string_view name);

  private:
    struct State;
    std::shared_ptr<State> state_;
};

/// Runs statements one after another. Not for several threads at once.
class Connection {
  public:
    explicit Connection(Database database) : database_(std::move(database)), options_(database_.options()) {}

    /// At first those of the database. Changes count for the next statements of this connection, but
    /// the number of threads belongs to the database.
    [[nodiscard]] Options& options() { return options_; }

    /// Runs one statement.
    [[nodiscard]] Result<QueryResult> query(std::string_view text);
    /// Runs statements separated by semicolons until one fails. Nothing runs if
    /// the text cannot be read as SQL.
    [[nodiscard]] Result<void> run(std::string_view text, const std::function<void(QueryResult)>& each);
    /// The plan of one query as JSON, without running it, also if there is an EXPLAIN in front of it.
    [[nodiscard]] Result<std::string> plan(std::string_view text);
    /// Joins in this order from now on, to compare it with the one that the optimiser takes. Each
    /// text is one that EXPLAIN (ORDERS) lists. A query fails if it has joins, but none of exactly these
    /// tables, or if the rule for the order of the joins is off.
    void set_join_orders(std::vector<std::string> orders) { join_orders_ = std::move(orders); }

    /// `cancel` of this token stops the statement that runs, from any thread. The statement gives
    /// an error, and nothing of it stays. The token stops all later ones too, until it is reset.
    void set_cancel_token(CancelToken token) { cancel_ = std::move(token); }

  private:
    Database database_;
    Options options_;
    std::vector<std::string> join_orders_;
    std::optional<CancelToken> cancel_;
};

} // namespace quarry

#pragma once

#include "engine/api/database.hpp"
#include "engine/common/json.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quarry {

struct StudioRun {
    std::vector<std::string> disabled_rules{};
    std::vector<std::string> join_orders{};
    std::uint64_t memory_limit = 0; // 0 is none
    bool with_rows = true;          // false: only the plan and the time are wanted
    bool keep_others = false;       // results of earlier runs
};

/// What the studio asks, for the browser and for tests. Every answer is JSON: the values that
/// studio/src/engine/core.ts names. Positions are bytes there. It has one database, the CSV files that are
/// being looked at, and the results that can still be shown. Not for several threads at once.
class Studio {
  public:
    using Answer = Result<std::string>;

    /// `cancel` stops every request but the short ones, until it is reset.
    explicit Studio(Options options = {}, CancelToken cancel = {});

    [[nodiscard]] Answer open_sample();
    [[nodiscard]] Answer tables();
    [[nodiscard]] Answer storage(std::string_view table);
    [[nodiscard]] Answer drop_table(std::string_view table);

    /// Room for a file. The caller writes its bytes to `csv_bytes` and then looks at it with `inspect_csv`.
    [[nodiscard]] Result<std::uint32_t> add_csv(std::string file_name, std::size_t bytes);
    /// Null if there is no such file.
    [[nodiscard]] char* csv_bytes(std::uint32_t file);
    [[nodiscard]] Answer inspect_csv(std::uint32_t file, const storage::CsvOptions& options);
    /// Reads every record with these columns, each a name and a type. `progress` hears the bytes.
    [[nodiscard]] Answer check_csv(std::uint32_t file, const std::vector<std::string>& names,
                                   const std::vector<std::string>& types,
                                   std::function<void(std::size_t)> progress = {});
    [[nodiscard]] Answer keep_csv(std::uint32_t file, std::string table);
    void drop_csv(std::uint32_t file) { files_.erase(file); }

    /// The plan document of one query, without running it.
    [[nodiscard]] Answer prepare(std::string_view text, const StudioRun& how);
    [[nodiscard]] Answer run(std::string_view text, const StudioRun& how);
    /// What the last run has done before its error, and all tables. It is said only once.
    [[nodiscard]] Answer done();
    [[nodiscard]] Answer rows(std::uint32_t result, std::size_t begin, std::size_t count);
    void free_result(std::uint32_t result) { results_.erase(result); }

  private:
    enum class Origin : std::uint8_t { sample, csv, query };
    struct Source {
        std::weak_ptr<const storage::Table> table; // that it was seen with
        Origin origin;
    };
    struct CsvFile {
        std::string name;
        std::string text;
        storage::CsvShape shape;
        std::optional<storage::CsvLoad> load;
    };

    [[nodiscard]] Result<void> put(const std::vector<storage::TablePtr>& tables, Origin origin);
    [[nodiscard]] std::string tables_json();
    void write_done(JsonWriter& out) const;
    void forget_done();
    [[nodiscard]] Result<CsvFile*> file(std::uint32_t id);
    [[nodiscard]] std::string free_name(std::string_view file_name) const;
    [[nodiscard]] Result<Connection> connection(const StudioRun& how) const;

    Database database_;
    CancelToken cancel_;
    std::map<std::string, Source> sources_; // by the name in lower case
    std::map<std::uint32_t, CsvFile> files_;
    std::map<std::uint32_t, QueryResult> results_;
    std::uint32_t last_id_ = 0;
    std::uint64_t statements_ = 0;      // of the last run that have worked
    std::vector<std::string> messages_; // of these
};

/// An error as JSON. `query` is the text that its place belongs to.
[[nodiscard]] std::string error_json(const Error& error, std::string_view query);

} // namespace quarry

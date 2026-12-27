#pragma once

#include "engine/common/error.hpp"
#include "engine/common/workers.hpp"
#include "engine/storage/catalogue.hpp"

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/// Reads CSV text into tables. Fields may be in double quotes and then contain
/// separators, line breaks and doubled quotes. An empty field without quotes is
/// NULL. Nothing is left out silently: what does not fit is reported with its line.
namespace quarry::storage {

/// How many records decide about the types.
inline constexpr std::size_t csv_sample = 2'048;
inline constexpr std::size_t max_csv_columns = 4'096;

struct CsvOptions {
    std::optional<char> delimiter{}; // empty: found from the sample
    std::optional<bool> header{};    // empty: found from the first record
};

/// What the file looks like. It can be shown and changed before the load.
struct CsvShape {
    char delimiter = ',';
    bool header = false;
    std::vector<ColumnInfo> columns;
    std::size_t sampled = 0; // records that were looked at, without the header
    /// For each column, whether its type was guessed. Then every value has to look
    /// like those that the guess came from, so that nothing of it gets lost. Who
    /// chooses a type clears it. Missing: the types were chosen.
    std::vector<bool> guessed;
};

struct CsvLoadOptions {
    WorkOptions work{};
    /// About how much text one worker takes at once. It never changes a result. For tests.
    std::size_t part_bytes = std::size_t{1} << 20U;
    /// Hears now and then how many bytes have been read, always in the thread that has called.
    std::function<void(std::size_t bytes)> progress{};
};

struct BadRow {
    std::size_t line = 0; // where the record begins, from 1
    std::string column;   // empty if the record itself is wrong
    std::string expected; // the type, or the number of fields
    std::string value;
    std::string reason;
    std::string hint; // what can be done, or empty
    /// Where the record is in the text, with its line end.
    std::size_t begin = 0;
    std::size_t end = 0;

    /// All of it as one sentence.
    [[nodiscard]] std::string to_string() const;
};

struct CsvLoad {
    TablePtr table; // the rows that fit
    std::vector<BadRow> bad;
    std::size_t lines = 0;
    std::size_t blank = 0; // blank lines, which are no records
};

/// A text for messages: long ones are cut, and what is no UTF-8 becomes a question mark.
[[nodiscard]] std::string excerpt(std::string_view text, std::size_t longest = 100);

/// Looks at the first records: separator, header, names and types.
[[nodiscard]] Result<CsvShape> inspect_csv(std::string_view text, const CsvOptions& options = {});

/// Reads everything. Bad rows are not an error here; the caller has to decide.
/// A quote that is never closed is one, because it hides the rest of the text.
[[nodiscard]] Result<CsvLoad> load_csv(std::string_view text, const CsvShape& shape, std::string name,
                                       const CsvLoadOptions& options = {});

} // namespace quarry::storage

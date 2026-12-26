#pragma once

#include "engine/common/workers.hpp"
#include "engine/storage/catalogue.hpp"
#include "engine/storage/encoding.hpp"
#include "engine/storage/file.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/// Tables in a `.qry` file. docs/internals/file-format.md describes every byte.
namespace quarry::storage {

inline constexpr std::string_view header_magic = "\x89QRY\r\n\x1a\n";
inline constexpr std::string_view trailer_magic = "\r\nQRYEND";
inline constexpr std::uint32_t format_version = 1;
inline constexpr std::size_t header_size = 16;
inline constexpr std::size_t trailer_size = 16;

/// Rows of a row group. Only the last one of a table can have fewer.
inline constexpr std::size_t group_rows = 122'880;
/// Longer texts are cut in a zone map.
inline constexpr std::size_t zone_text = 32;

/// The values of one column in one row group.
struct Segment {
    std::uint64_t offset = 0; // in the file
    std::uint32_t size = 0;
    std::uint32_t checksum = 0;
    std::uint32_t rows = 0;
    std::uint32_t nulls = 0;
    Encoding encoding = Encoding::plain;
    /// What the writer has expected and tried, see EncodedValues.
    Estimates estimates{};
    std::uint8_t rejected = 0;
};

/// The segments of one column. The smallest and the largest value of a segment are
/// null if it has only nulls. A long text is cut: then the smallest value is not
/// above any of the texts, and the largest one ends with the byte FF, which no text
/// has, and is above all of them.
struct StoredColumn {
    std::vector<Segment> segments;
    std::shared_ptr<const Column> smallest;
    std::shared_ptr<const Column> largest;
};

/// The values of a segment after decoding. All rows share the memory.
class SegmentValues {
  public:
    SegmentValues() = default;
    SegmentValues(DecodedValues values, std::shared_ptr<const std::vector<std::uint8_t>> validity)
        : values_(std::move(values)), validity_(std::move(validity)) {}

    /// `count` rows from `begin` on.
    [[nodiscard]] Vector rows(std::size_t begin, std::size_t count) const;

    /// With codes, a row that is not null has the entry with the number of its code.
    [[nodiscard]] bool has_codes() const { return values_.codes != nullptr; }
    [[nodiscard]] const std::vector<std::uint32_t>& codes() const { return *values_.codes; }
    [[nodiscard]] const Vector& entries() const { return values_.entries; }
    [[nodiscard]] std::size_t entry_count() const { return values_.entry_count; }
    [[nodiscard]] bool has_nulls() const { return validity_ != nullptr; }
    [[nodiscard]] bool is_valid(std::size_t row) const { return !validity_ || (*validity_)[row] != 0; }

  private:
    DecodedValues values_;
    std::shared_ptr<const std::vector<std::uint8_t>> validity_; // null if nothing is null
};

/// Where the rows of a table are in a file. The name in messages is the one that
/// the table has in the file.
struct StoredTable {
    SourcePtr source;
    std::string name;
    std::vector<ColumnInfo> columns;
    std::size_t rows = 0;
    std::vector<StoredColumn> data;

    [[nodiscard]] std::size_t groups() const { return (rows + group_rows - 1) / group_rows; }
    /// An error that names the column and the row group, both as people count.
    [[nodiscard]] std::unexpected<Error> damaged(std::string_view reason, std::size_t column,
                                                 std::size_t group) const;

    /// The bytes of a segment, if their checksum is right.
    [[nodiscard]] Result<std::string> read_bytes(std::size_t column, std::size_t group) const;
    /// Turns bytes, which may be wrong, into values.
    [[nodiscard]] Result<SegmentValues> decode_segment(std::size_t column, std::size_t group,
                                                       std::string bytes) const;
    [[nodiscard]] Result<SegmentValues> read_segment(std::size_t column, std::size_t group) const;
};

/// Reads the list of tables. The rows are read when they are needed.
[[nodiscard]] Result<std::vector<TablePtr>> open_tables(const SourcePtr& source);

/// Reads every segment and compares it with its zone map.
[[nodiscard]] Result<void> verify(const StoredTable& table);

/// Writes tables one after the other. Not more than one row group is in memory.
class TableWriter {
  public:
    /// The columns of a row group are encoded by all `workers`, if there are some.
    explicit TableWriter(ByteSink& sink, Workers* workers = nullptr);
    ~TableWriter();
    TableWriter(const TableWriter&) = delete;
    TableWriter(TableWriter&&) = delete;
    TableWriter& operator=(const TableWriter&) = delete;
    TableWriter& operator=(TableWriter&&) = delete;

    [[nodiscard]] Result<void> begin_table(std::string_view name, const std::vector<ColumnInfo>& columns);
    [[nodiscard]] Result<void> add(const DataChunk& chunk);
    /// Statistics that are known already are not computed again.
    [[nodiscard]] Result<void> end_table(StatisticsPtr statistics = nullptr);

    /// A whole table. Segments from another file are copied after a look at their checksums.
    [[nodiscard]] Result<void> write(const Table& table);

    /// The list of tables. Nothing can be added after it.
    [[nodiscard]] Result<void> finish();

  private:
    /// Writes the rows that are waiting as one row group.
    [[nodiscard]] Result<void> flush();

    struct State;
    std::unique_ptr<State> state_;
};

} // namespace quarry::storage

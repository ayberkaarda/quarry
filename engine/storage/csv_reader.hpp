#pragma once

#include <cstddef>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quarry::storage {

struct CsvField {
    std::string_view text;
    bool quoted = false;
};

struct CsvRecord {
    std::vector<CsvField> fields;
    std::size_t line = 0;     // where it begins, from 1
    std::string_view problem; // why it cannot be split into fields, or empty
    /// If a quote is never closed, the line where it was opened. The record then
    /// goes to the end of the text, and nobody knows what it should have been.
    std::optional<std::size_t> open_quote;
};

/// Splits CSV text into records. Lines end with \n, \r\n or \r.
class CsvReader {
  public:
    /// A byte order mark at the begin of a file is no part of the first field.
    CsvReader(std::string_view text, char delimiter, bool begins_file = true);

    /// Returns false at the end. The fields are valid until the next call.
    [[nodiscard]] bool next(CsvRecord& record);
    /// What was not read yet.
    [[nodiscard]] std::string_view rest() const { return text_.substr(at_); }
    /// The number of the line that was read last.
    [[nodiscard]] std::size_t lines() const { return line_; }

  private:
    [[nodiscard]] bool at_line_end() const { return text_[at_] == '\n' || text_[at_] == '\r'; }
    void end_line();
    void skip_line();
    [[nodiscard]] bool quoted_field(CsvRecord& record);

    std::string_view text_;
    char delimiter_;
    std::size_t at_ = 0;
    std::size_t line_ = 0;
    std::deque<std::string> unquoted_; // fields that had doubled quotes; they never move
    std::size_t unquoted_used_ = 0;
};

} // namespace quarry::storage

#include "engine/storage/csv_reader.hpp"

#include <algorithm>

namespace quarry::storage {

CsvReader::CsvReader(std::string_view text, char delimiter, bool begins_file)
    : text_(text), delimiter_(delimiter) {
    static constexpr std::string_view byte_order_mark = "\xef\xbb\xbf";
    if (begins_file && text_.starts_with(byte_order_mark))
        text_.remove_prefix(byte_order_mark.size());
}

void CsvReader::end_line() {
    if (at_ < text_.size() && text_[at_] == '\r')
        ++at_;
    // After \r a \n belongs to the same line end.
    if (at_ < text_.size() && text_[at_] == '\n')
        ++at_;
}

void CsvReader::skip_line() {
    at_ = std::min(text_.find_first_of("\r\n", at_), text_.size());
    end_line();
}

bool CsvReader::quoted_field(CsvRecord& record) {
    ++at_;
    const std::size_t begin = at_;
    const std::size_t line = line_;
    bool doubled = false;
    while (true) {
        const std::size_t quote = text_.find('"', at_);
        const std::size_t end = std::min(quote, text_.size());
        for (std::size_t index = at_; index < end; ++index) {
            const bool line_end =
                text_[index] == '\n' ||
                (text_[index] == '\r' && (index + 1 == text_.size() || text_[index + 1] != '\n'));
            line_ += line_end ? 1 : 0;
        }
        if (quote == std::string_view::npos) {
            // No line begins after a line break at the very end.
            line_ -= text_.ends_with('\n') || text_.ends_with('\r') ? 1 : 0;
            at_ = text_.size();
            record.fields.push_back({text_.substr(begin), true});
            record.problem = "the quote is never closed";
            record.open_quote = line;
            return false;
        }
        at_ = quote + 1;
        if (at_ == text_.size() || text_[at_] != '"')
            break;
        doubled = true;
        ++at_;
    }
    std::string_view field = text_.substr(begin, at_ - 1 - begin);
    if (doubled) {
        if (unquoted_used_ == unquoted_.size())
            unquoted_.emplace_back();
        std::string& copy = unquoted_[unquoted_used_++];
        copy.clear();
        for (std::size_t index = 0; index < field.size(); ++index) {
            copy += field[index];
            if (field[index] == '"')
                ++index;
        }
        field = copy;
    }
    record.fields.push_back({field, true});
    if (at_ == text_.size() || text_[at_] == delimiter_ || at_line_end())
        return true;
    record.problem = "there is text after the closing quote";
    return false;
}

bool CsvReader::next(CsvRecord& record) {
    record.fields.clear();
    record.problem = {};
    record.open_quote.reset();
    unquoted_used_ = 0;
    if (at_ >= text_.size())
        return false;
    record.line = ++line_;
    while (true) {
        if (at_ < text_.size() && text_[at_] == '"') {
            if (!quoted_field(record)) {
                skip_line();
                return true;
            }
        } else {
            const std::size_t begin = at_;
            while (at_ < text_.size() && text_[at_] != delimiter_ && !at_line_end())
                ++at_;
            record.fields.push_back({text_.substr(begin, at_ - begin), false});
        }
        if (at_ == text_.size())
            return true;
        if (at_line_end()) {
            end_line();
            return true;
        }
        ++at_;
    }
}

} // namespace quarry::storage

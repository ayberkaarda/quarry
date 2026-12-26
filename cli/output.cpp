#include "output.hpp"

#include "engine/common/text.hpp"
#include "engine/common/utf8.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <iterator>
#include <vector>

namespace quarry::cli {

namespace {

bool is_right_aligned(const Type& type) { return type.is_number(); }

/// Control characters would break the lines of a table, and bytes that are not
/// UTF-8 can only be in the text of a query.
std::string on_one_line(std::string_view text) {
    std::string result;
    std::size_t invalid = utf8::find_invalid(text);
    for (std::size_t index = 0; index < text.size(); ++index) {
        const char character = text[index];
        if (index == invalid) {
            std::format_to(std::back_inserter(result), "\\x{:02x}",
                           static_cast<unsigned>(static_cast<unsigned char>(character)));
            invalid = index + 1 + utf8::find_invalid(text.substr(index + 1));
            continue;
        }
        switch (character) {
        case '\n':
            result += "\\n";
            break;
        case '\r':
            result += "\\r";
            break;
        case '\t':
            result += "\\t";
            break;
        default:
            if (static_cast<unsigned char>(character) < 0x20 || character == 0x7f) {
                std::format_to(std::back_inserter(result), "\\x{:02x}", static_cast<unsigned>(character));
            } else {
                result += character;
            }
        }
    }
    return result;
}

std::string plural(std::size_t count, std::string_view word) {
    return std::format("{} {}{}", count, word, count == 1 ? "" : "s");
}

/// Columns below each other. The first row has the names.
std::string grid(const std::vector<std::vector<std::string>>& rows, const std::vector<bool>& right) {
    std::vector<std::size_t> widths(right.size());
    for (const auto& row : rows) {
        for (std::size_t index = 0; index < row.size(); ++index)
            widths[index] = std::max(widths[index], utf8::length(row[index]));
    }
    std::string result;
    for (std::size_t number = 0; number < rows.size(); ++number) {
        std::string line;
        for (std::size_t index = 0; index < widths.size(); ++index) {
            const std::string& cell = rows[number][index];
            const std::string space(widths[index] - utf8::length(cell), ' ');
            line += index == 0 ? "" : "  ";
            line += right[index] ? space + cell : cell + space;
        }
        line.erase(line.find_last_not_of(' ') + 1);
        result += line + '\n';
        if (number > 0)
            continue;
        for (std::size_t index = 0; index < widths.size(); ++index) {
            result += (index == 0 ? "" : "  ") + std::string(widths[index], '-');
        }
        result += '\n';
    }
    return result;
}

std::string csv_field(const std::string& text, bool quote) {
    if (!quote && text.find_first_of(",\"\r\n") == std::string::npos)
        return text;
    std::string result = "\"";
    for (const char character : text) {
        if (character == '"')
            result += '"';
        result += character;
    }
    return result + '"';
}

std::string json_text(std::string_view text) {
    std::string result = "\"";
    for (const char character : text) {
        switch (character) {
        case '"':
            result += "\\\"";
            break;
        case '\\':
            result += "\\\\";
            break;
        case '\n':
            result += "\\n";
            break;
        case '\r':
            result += "\\r";
            break;
        case '\t':
            result += "\\t";
            break;
        default:
            if (static_cast<unsigned char>(character) < 0x20) {
                std::format_to(std::back_inserter(result), "\\u{:04x}", static_cast<unsigned>(character));
            } else {
                result += character;
            }
        }
    }
    return result + '"';
}

std::string json_value(const Vector& vector, std::size_t row) {
    if (!vector.is_valid(row))
        return "null";
    const std::string text = to_text(vector, row);
    // JSON has no numbers for nan and infinity.
    const bool plain = vector.type().is(TypeId::boolean) ||
                       (vector.type().is_number() && !vector.type().is(TypeId::real)) ||
                       (vector.type().is(TypeId::real) && std::isfinite(vector.at<double>(row)));
    return plain ? text : json_text(text);
}

std::string render_table(QueryResult& result) {
    std::vector<std::vector<std::string>> rows(1);
    std::vector<bool> right;
    for (const ColumnInfo& column : result.columns()) {
        rows[0].push_back(on_one_line(column.name));
        right.push_back(is_right_aligned(column.type));
    }
    while (const auto chunk = result.next()) {
        for (std::size_t row = 0; row < chunk->size; ++row) {
            std::vector<std::string>& cells = rows.emplace_back();
            for (const Vector& column : chunk->columns)
                cells.push_back(on_one_line(to_text(column, row)));
        }
    }
    return grid(rows, right) + std::format("({})\n", plural(result.rows(), "row"));
}

std::string render_csv(QueryResult& result) {
    std::string text;
    for (const ColumnInfo& column : result.columns()) {
        text += (text.empty() ? "" : ",") + csv_field(column.name, column.name.empty());
    }
    text += '\n';
    while (const auto chunk = result.next()) {
        for (std::size_t row = 0; row < chunk->size; ++row) {
            for (std::size_t index = 0; index < chunk->columns.size(); ++index) {
                if (index > 0)
                    text += ',';
                const Vector& column = chunk->columns[index];
                if (!column.is_valid(row))
                    continue; // empty without quotes is NULL
                const std::string value = to_text(column, row);
                text += csv_field(value, value.empty());
            }
            text += '\n';
        }
    }
    return text;
}

std::string render_json(QueryResult& result) {
    std::string text = "{\"columns\":[";
    for (std::size_t index = 0; index < result.columns().size(); ++index) {
        const ColumnInfo& column = result.columns()[index];
        text += std::format("{}{{\"name\":{},\"type\":\"{}\"}}", index == 0 ? "" : ",",
                            json_text(column.name), column.type.to_string());
    }
    text += "],\"rows\":[";
    bool first = true;
    while (const auto chunk = result.next()) {
        for (std::size_t row = 0; row < chunk->size; ++row) {
            text += first ? "\n[" : ",\n[";
            first = false;
            for (std::size_t index = 0; index < chunk->columns.size(); ++index) {
                text += (index == 0 ? "" : ",") + json_value(chunk->columns[index], row);
            }
            text += ']';
        }
    }
    return text + "]}\n";
}

} // namespace

std::string render(QueryResult& result, Format format) {
    if (!result.has_rows()) {
        return format == Format::json ? std::format("{{\"message\":{}}}\n", json_text(result.message()))
                                      : result.message() + "\n";
    }
    if (format == Format::csv)
        return render_csv(result);
    return format == Format::json ? render_json(result) : render_table(result);
}

std::string render(const Error& error, std::string_view query) {
    // One for each ErrorCode, in the same order.
    static constexpr auto kinds = std::to_array<std::string_view>(
        {"syntax error", "not supported", "error", "overflow", "conversion error", "error", "error",
         "limit reached", "out of memory", "cancelled", "file error", "damaged file"});
    static_assert(kinds.size() == static_cast<std::size_t>(ErrorCode::damaged) + 1);
    std::string result = std::format("{}: {}\n", kinds[static_cast<std::size_t>(error.code)], error.message);
    if (error.where && error.where->begin <= query.size() && !query.empty()) {
        const std::size_t begin = error.where->begin;
        std::size_t line_begin = begin == 0 ? 0 : query.rfind('\n', begin - 1);
        line_begin = begin == 0 || line_begin == std::string_view::npos ? 0 : line_begin + 1;
        const std::size_t line_end = std::min(query.find('\n', begin), query.size());
        const auto number = std::ranges::count(query.substr(0, line_begin), '\n') + 1;
        // Long lines are cut, so that the mark stays visible.
        static constexpr std::size_t around = 60;
        std::size_t from = begin - line_begin > around ? begin - around : line_begin;
        while (from < begin && utf8::continues(query[from]))
            ++from;
        std::size_t to = std::min(line_end, begin + around);
        while (to < line_end && utf8::continues(query[to]))
            ++to;
        const std::string place = std::format("line {}: ", number);
        const std::size_t end = std::clamp<std::size_t>(error.where->end, begin, to);
        const std::string mistake = on_one_line(query.substr(begin, end - begin));
        const std::size_t marked = std::max<std::size_t>(utf8::length(mistake), 1);
        const std::string before = on_one_line(query.substr(from, begin - from));
        result += place + before + on_one_line(query.substr(begin, to - begin)) + '\n';
        result += std::string(place.size() + utf8::length(before), ' ') + std::string(marked, '^') + '\n';
    }
    if (!error.hint.empty())
        result += "hint: " + error.hint + '\n';
    return result;
}

std::string render(const storage::CsvShape& shape) {
    std::vector<std::vector<std::string>> rows = {{"column", "type"}};
    for (const ColumnInfo& column : shape.columns)
        rows.push_back({on_one_line(column.name), column.type.to_string()});
    const std::string separator = shape.delimiter == '\t' ? "tab" : std::string(1, shape.delimiter);
    return std::format("separator: {}\nfirst line: {}\ntypes from the first {}\n\n{}\n", separator,
                       shape.header ? "names" : "data", plural(shape.sampled, "record"),
                       grid(rows, {false, false}));
}

std::string render(const storage::CsvLoad& load) {
    static constexpr std::size_t shown = 20;
    std::string result;
    for (std::size_t index = 0; index < std::min(shown, load.bad.size()); ++index) {
        result += on_one_line(load.bad[index].to_string()) + '\n';
    }
    if (load.bad.size() > shown) {
        result += "also bad: line";
        for (std::size_t index = shown; index < load.bad.size(); ++index) {
            std::format_to(std::back_inserter(result), "{} {}", index == shown ? "" : ",",
                           load.bad[index].line);
        }
        result += '\n';
    }
    if (load.blank > 0)
        result += plural(load.blank, "blank line") + " skipped\n";
    return result;
}

} // namespace quarry::cli

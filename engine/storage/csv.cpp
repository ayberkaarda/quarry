#include "engine/storage/csv.hpp"

#include "engine/common/guard.hpp"
#include "engine/common/text.hpp"
#include "engine/common/utf8.hpp"
#include "engine/storage/csv_reader.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <variant>

namespace quarry::storage {

namespace {

constexpr bool is_digit(char character) { return character >= '0' && character <= '9'; }

/// A line without anything is no record, unless there is only one column: then
/// it is a NULL.
bool is_blank(const CsvRecord& record) {
    return record.problem.empty() && record.fields.size() == 1 && record.fields[0].text.empty() &&
           !record.fields[0].quoted;
}

/// A number that is written in the usual way: 12, -0.50 or 1.5e3.
struct PlainNumber {
    std::string_view whole;    // without the sign
    std::string_view fraction; // the digits after the point
    std::string_view exponent; // what stands after the e
    bool point = false;
    bool has_exponent = false;
};

/// Empty if the text is no number, or if it is written in a way that would get
/// lost, as in 007, +1 or a number with spaces around it.
std::optional<PlainNumber> plain_number(std::string_view text) {
    if (text.starts_with('-'))
        text.remove_prefix(1);
    PlainNumber number;
    const std::size_t exponent = text.find_first_of("eE");
    if (exponent != std::string_view::npos) {
        number.has_exponent = true;
        number.exponent = text.substr(exponent + 1);
        text = text.substr(0, exponent);
    }
    const std::size_t point = text.find('.');
    if (point != std::string_view::npos) {
        number.point = true;
        number.fraction = text.substr(point + 1);
        text = text.substr(0, point);
    }
    number.whole = text;
    const bool plain = !number.whole.empty() && std::ranges::all_of(number.whole, is_digit) &&
                       std::ranges::all_of(number.fraction, is_digit) &&
                       (number.whole.size() == 1 || number.whole[0] != '0') &&
                       number.point == !number.fraction.empty();
    return plain ? std::optional(number) : std::nullopt;
}

/// Whether both numbers have the same digits, wherever their points and exponents are.
bool same_number(const PlainNumber& a, const PlainNumber& b) {
    struct Digits {
        std::string text;          // without zeros at the begin and at the end
        std::int64_t exponent = 0; // of the last digit
    };
    const auto digits = [](const PlainNumber& number) -> std::optional<Digits> {
        Digits result{std::string(number.whole) + std::string(number.fraction), 0};
        result.text.erase(0, std::min(result.text.find_first_not_of('0'), result.text.size()));
        if (result.text.empty())
            return result;
        if (number.has_exponent) {
            std::string_view text = number.exponent;
            if (text.starts_with('+'))
                text.remove_prefix(1);
            const char* const begin = text.data();
            const char* const end = begin + text.size();
            // A longer exponent would need a text of a billion zeros to be a DOUBLE.
            std::int32_t exponent = 0;
            if (std::from_chars(begin, end, exponent) != std::from_chars_result{end, std::errc()})
                return std::nullopt;
            result.exponent = exponent;
        }
        result.exponent -= static_cast<std::int64_t>(number.fraction.size());
        const std::size_t used = result.text.find_last_not_of('0') + 1;
        result.exponent += static_cast<std::int64_t>(result.text.size() - used);
        result.text.resize(used);
        return result;
    };
    const auto x = digits(a);
    const auto y = digits(b);
    return x && y && x->text == y->text && x->exponent == y->exponent;
}

/// Whether the DOUBLE that is nearest to the number is written with the same value again.
bool survives_as_double(std::string_view text, const PlainNumber& number) {
    const Type type{TypeId::real};
    const auto value = read_value<double>(text, type);
    if (!value)
        return false;
    // Different numbers of so few digits are different DOUBLEs, so nothing can get lost.
    if (number.whole.size() + number.fraction.size() <= std::numeric_limits<double>::digits10 &&
        std::isnormal(*value)) {
        return true;
    }
    std::string written;
    write_value<double>(written, type, *value);
    const auto again = plain_number(written);
    return again && same_number(number, *again);
}

/// Why a value does not look like those that a type is guessed from, or empty. That
/// the type can hold the value is checked elsewhere.
std::string_view lost_in(const Type& type, std::string_view text) {
    if (type.is(TypeId::boolean) && !same_name(text, "true") && !same_name(text, "false"))
        return "this is neither true nor false";
    if (!type.is_number())
        return {};
    const auto number = plain_number(text);
    if (!number)
        return "a zero in front, a plus sign or a space would get lost";
    if (type.is(TypeId::real) && !survives_as_double(text, *number))
        return "a DOUBLE cannot hold all digits of this number";
    return {};
}

/// Which types can hold all values of a column that were seen so far.
class TypeGuess {
  public:
    void add(const CsvField& field) {
        if (field.text.empty() && !field.quoted)
            return;
        any_ = true;
        const std::string_view text = field.text;
        boolean_ = boolean_ && (same_name(text, "true") || same_name(text, "false"));
        date_ = date_ && read_value<std::int32_t>(text, Type{TypeId::date}).has_value();
        // A date alone is a timestamp too, so a column can have both.
        timestamp_ = timestamp_ && read_value<std::int64_t>(text, Type{TypeId::timestamp}).has_value();
        if (number_)
            add_number(text);
    }

    [[nodiscard]] Type type() const {
        if (!any_)
            return Type{TypeId::varchar};
        if (boolean_)
            return Type{TypeId::boolean};
        if (number_) {
            if (exponent_ || whole_ + scale_ > max_decimal_width)
                return Type{real_ ? TypeId::real : TypeId::varchar};
            if (scale_ == 0 && !point_) {
                if (integer_)
                    return Type{TypeId::integer};
                if (bigint_)
                    return Type{TypeId::bigint};
            }
            // Room for larger numbers later in the file, as far as it costs no memory.
            const bool small = whole_ + scale_ <= max_short_decimal_width;
            return Type::decimal(small ? max_short_decimal_width : max_decimal_width,
                                 static_cast<std::uint8_t>(scale_));
        }
        if (date_)
            return Type{TypeId::date};
        if (timestamp_)
            return Type{TypeId::timestamp};
        return Type{TypeId::varchar};
    }

    /// Whether the values are texts that are no numbers, as names of columns are.
    [[nodiscard]] bool is_name() const { return !number_ && type().is(TypeId::varchar); }

  private:
    void add_number(std::string_view text) {
        const auto number = plain_number(text);
        number_ = number.has_value();
        if (!number)
            return;
        point_ = point_ || number->point;
        exponent_ = exponent_ || number->has_exponent;
        whole_ = std::max(whole_, number->whole.size());
        scale_ = std::max(scale_, number->fraction.size());
        real_ = real_ && survives_as_double(text, *number);
        integer_ = integer_ && read_value<std::int32_t>(text, Type{TypeId::integer}).has_value();
        bigint_ = bigint_ && read_value<std::int64_t>(text, Type{TypeId::bigint}).has_value();
    }

    bool any_ = false;
    bool boolean_ = true;
    bool number_ = true;
    bool integer_ = true;
    bool bigint_ = true;
    bool point_ = false;
    bool exponent_ = false;
    bool real_ = true;
    bool date_ = true;
    bool timestamp_ = true;
    std::size_t whole_ = 0;
    std::size_t scale_ = 0;
};

/// The separator that gives most records the same number of fields, and more than one.
char find_delimiter(std::string_view text) {
    static constexpr std::array<char, 4> candidates = {',', ';', '\t', '|'};
    char best = ',';
    std::size_t best_same = 0;
    std::size_t best_fields = 1;
    for (const char candidate : candidates) {
        CsvReader reader(text, candidate);
        CsvRecord record;
        std::size_t fields = 0;
        std::size_t same = 0;
        for (std::size_t count = 0; count < csv_sample && reader.next(record); ++count) {
            if (is_blank(record))
                continue;
            if (fields == 0)
                fields = record.fields.size();
            same += record.problem.empty() && record.fields.size() == fields ? 1 : 0;
        }
        if (fields > 1 && (same > best_same || (same == best_same && fields > best_fields))) {
            best = candidate;
            best_same = same;
            best_fields = fields;
        }
    }
    return best;
}

/// Names of columns are texts, and none of them is missing or there twice.
bool looks_like_header(const CsvRecord& record) {
    std::set<std::string> names;
    return std::ranges::all_of(record.fields, [&](const CsvField& field) {
        TypeGuess guess;
        guess.add(field);
        return !field.text.empty() && guess.is_name() && names.insert(lower_case(field.text)).second;
    });
}

std::vector<std::string> column_names(const CsvRecord& first, bool header) {
    std::vector<std::string> names;
    std::set<std::string> used;
    for (std::size_t index = 0; index < first.fields.size(); ++index) {
        std::string name;
        if (header) {
            const std::string_view text = first.fields[index].text;
            const std::size_t begin = text.find_first_not_of(" \t");
            if (begin != std::string_view::npos)
                name = excerpt(text.substr(begin, text.find_last_not_of(" \t") - begin + 1));
        }
        if (name.empty())
            name = std::format("column{}", index + 1);
        std::string unique = name;
        for (std::size_t number = 2; !used.insert(lower_case(unique)).second; ++number)
            unique = std::format("{}_{}", name, number);
        names.push_back(std::move(unique));
    }
    return names;
}

/// How to load a column whose type was guessed too narrow.
std::string way_out(std::string_view name) {
    const bool word = std::ranges::all_of(name, [](char character) {
        return is_digit(character) || character == '_' || (character >= 'a' && character <= 'z') ||
               (character >= 'A' && character <= 'Z');
    });
    const std::string_view quote = word ? "" : "\"";
    return std::format("--type {0}{1}=VARCHAR{0} keeps every value as it is", quote, name);
}

std::string field_count(std::size_t count) { return std::format("{} field{}", count, count == 1 ? "" : "s"); }

std::unexpected<Error> never_closed(std::size_t line) {
    return fail(ErrorCode::damaged,
                std::format("the quote that is opened in line {} is never closed, so the rest of the "
                            "file cannot be read",
                            line),
                "close it, or write a quote that belongs to the text twice inside of quotes");
}

/// Reads the fields of records into columns that are built up. One for each part of the text.
class Loader {
  public:
    explicit Loader(const CsvShape& shape) : shape_(shape) {
        for (const ColumnInfo& column : shape.columns)
            columns_.push_back(std::make_shared<Column>(column.type));
    }

    /// The problem, if the record does not fit. Then nothing was added.
    std::optional<BadRow> add(const CsvRecord& record) {
        if (!record.problem.empty()) {
            const std::string column = record.fields.size() <= shape_.columns.size()
                                           ? shape_.columns[record.fields.size() - 1].name
                                           : "";
            return BadRow{
                record.line, column, "", excerpt(record.fields.back().text), std::string(record.problem), ""};
        }
        if (record.fields.size() != shape_.columns.size()) {
            return BadRow{record.line,
                          "",
                          field_count(shape_.columns.size()),
                          "",
                          field_count(record.fields.size()) + " found",
                          ""};
        }
        for (std::size_t index = 0; index < record.fields.size(); ++index) {
            const std::string_view reason = check(record.fields[index], index);
            if (reason.empty())
                continue;
            const ColumnInfo& column = shape_.columns[index];
            return BadRow{record.line,
                          column.name,
                          column.type.to_string(),
                          excerpt(record.fields[index].text),
                          std::string(reason),
                          is_guessed(index) && !column.type.is(TypeId::varchar) ? way_out(column.name) : ""};
        }
        for (std::size_t index = 0; index < columns_.size(); ++index)
            commit(index);
        ++rows_;
        return std::nullopt;
    }

    [[nodiscard]] std::size_t rows() const { return rows_; }
    [[nodiscard]] Column& column(std::size_t index) { return *columns_[index]; }

  private:
    struct Slot {
        bool null = true;
        std::variant<std::uint8_t, std::int32_t, std::int64_t, Int128, double, std::string_view> value;
    };

    [[nodiscard]] bool is_guessed(std::size_t index) const {
        return index < shape_.guessed.size() && shape_.guessed[index];
    }

    std::string_view check(const CsvField& field, std::size_t index) {
        slots_.resize(columns_.size());
        Slot& slot = slots_[index];
        slot.null = field.text.empty() && !field.quoted;
        if (slot.null)
            return {};
        const Type& type = shape_.columns[index].type;
        if (type.is(TypeId::varchar) && utf8::find_invalid(field.text) != field.text.size())
            return "the text is not UTF-8";
        return dispatch(type.physical(), [&]<class T>() -> std::string_view {
            const auto value = read_value<T>(field.text, type, ExtraDigits::refuse);
            if (!value)
                return value.error();
            slot.value = *value;
            return is_guessed(index) ? lost_in(type, field.text) : std::string_view();
        });
    }
    void commit(std::size_t index) {
        const Slot& slot = slots_[index];
        if (slot.null) {
            columns_[index]->append_null();
            return;
        }
        std::visit([&]<class T>(const T& value) { columns_[index]->append_value<T>(value); }, slot.value);
    }

    const CsvShape& shape_;
    std::vector<std::shared_ptr<Column>> columns_;
    std::vector<Slot> slots_;
    std::size_t rows_ = 0;
};

/// The records of a part of the text. Its lines are counted from 1.
struct Part {
    explicit Part(const CsvShape& shape) : loader(shape) {}

    Loader loader;
    std::vector<BadRow> bad;
    std::size_t lines = 0;
    std::size_t blank = 0;
    std::size_t bytes = 0;                 // that were read
    std::optional<std::size_t> open_quote; // the line, if the last record has no end in this part

    /// Reads records until at least `enough` bytes are gone.
    /// `progress` can be null.
    Result<void> read(std::string_view text, std::size_t enough, const CsvShape& shape,
                      const WorkOptions& work, const std::function<void(std::size_t)>* progress = nullptr);
};

Result<void> Part::read(std::string_view text, std::size_t enough, const CsvShape& shape,
                        const WorkOptions& work, const std::function<void(std::size_t)>* progress) {
    static constexpr std::size_t before_check = 1'024;
    CsvReader reader(text, shape.delimiter, false);
    CsvRecord record;
    for (std::size_t number = 0; bytes < enough; ++number) {
        if (number % before_check == 0) {
            QUARRY_CHECK(work.check());
            if (progress != nullptr)
                (*progress)(bytes);
        }
        const std::size_t line = reader.lines();
        if (!reader.next(record))
            break;
        if (record.open_quote) {
            open_quote = record.open_quote;
            lines = line; // the record is read again
            return {};
        }
        if (is_blank(record) && shape.columns.size() > 1) {
            ++blank;
        } else if (auto problem = loader.add(record)) {
            problem->begin = bytes;
            problem->end = text.size() - reader.rest().size();
            bad.push_back(std::move(*problem));
        }
        bytes = text.size() - reader.rest().size();
    }
    lines = reader.lines();
    return {};
}

/// Cuts text that begins with a record into parts for the workers, about `size` bytes each. A line
/// end that is inside of quotes ends no record. Whether it is can be seen from the number of quotes
/// before it, but not if a text without quotes around it has one inside. So a cut can be
/// wrong. Then the part before it ends in an open quote.
class Cutter {
  public:
    Cutter(std::string_view text, std::size_t size, std::size_t most)
        : text_(text), size_(size), quotes_(std::min(most, (text.size() + size - 1) / size)) {}

    /// Parts from the begin of the text on, without a gap. None if no line ends where it should.
    Result<std::vector<std::string_view>> cut(const WorkOptions& work) {
        QUARRY_CHECK(run_tasks(work.workers, quotes_.size(), [&](std::size_t index) -> Result<void> {
            quotes_[index] =
                static_cast<std::size_t>(std::ranges::count(text_.substr(index * size_, size_), '"'));
            return {};
        }));
        std::vector<std::string_view> parts;
        std::size_t begin = 0;
        std::size_t quotes = 0;
        for (std::size_t index = 1; index <= quotes_.size() && index * size_ < text_.size(); ++index) {
            quotes += quotes_[index - 1];
            const auto end = next_record(index * size_, quotes % 2 == 1);
            if (!end)
                continue; // this part belongs to the one before
            parts.push_back(text_.substr(begin, *end - begin));
            begin = *end;
        }
        if (quotes_.size() * size_ >= text_.size())
            parts.push_back(text_.substr(begin));
        return parts;
    }

  private:
    /// The first place from `at` on where a line begins and no quote is open.
    [[nodiscard]] std::optional<std::size_t> next_record(std::size_t at, bool open) const {
        const std::size_t end = std::min(at + size_, text_.size());
        for (; at < end; ++at) {
            const bool begins = text_[at - 1] == '\n' || (text_[at - 1] == '\r' && text_[at] != '\n');
            if (begins && !open)
                return at;
            open = open != (text_[at] == '"');
        }
        return std::nullopt;
    }

    std::string_view text_;
    std::size_t size_;
    std::vector<std::size_t> quotes_; // in each part
};

/// About how many lines a text has, from small pieces of all of it.
std::size_t rough_lines(std::string_view text) {
    static constexpr std::size_t pieces = 256;
    static constexpr std::size_t size = 1'024;
    const std::size_t distance = text.size() / pieces;
    if (distance <= size)
        return static_cast<std::size_t>(std::ranges::count(text, '\n'));
    std::size_t lines = 0;
    for (std::size_t index = 0; index < pieces; ++index)
        lines += static_cast<std::size_t>(std::ranges::count(text.substr(index * distance, size), '\n'));
    return lines * (distance / size + 1);
}

/// Puts the parts of the text together again.
class CsvLoading {
  public:
    /// `line` and `begin` are what was read before.
    CsvLoading(const CsvShape& shape, const CsvLoadOptions& options, std::size_t line, std::size_t begin)
        : shape_(shape), options_(options), line_(line), begin_(begin) {
        for (const ColumnInfo& column : shape.columns)
            columns_.push_back(std::make_shared<Column>(column.type));
    }
    ~CsvLoading() { discard(options_.work.workers, std::move(columns_), bytes_); }
    CsvLoading(const CsvLoading&) = delete;
    CsvLoading(CsvLoading&&) = delete;
    CsvLoading& operator=(const CsvLoading&) = delete;
    CsvLoading& operator=(CsvLoading&&) = delete;

    Result<void> read(std::string_view text) {
        const std::size_t threads = options_.work.threads();
        const std::size_t size = std::max<std::size_t>(options_.part_bytes, 1);
        const std::size_t whole = text.size();
        std::size_t most = threads;
        const auto report = [&](std::size_t bytes) { options_.progress(begin_ + bytes); };
        const std::function<void(std::size_t)> report_part = report;
        while (!text.empty()) {
            std::vector<std::string_view> cuts;
            const bool in_one = threads == 1 && size >= CsvLoadOptions{}.part_bytes;
            if (options_.progress)
                report(bytes_);
            if (in_one) {
                cuts.push_back(text);
            } else {
                QUARRY_ASSIGN(cuts, Cutter(text, size, most).cut(options_.work));
            }
            std::vector<std::unique_ptr<Part>> parts(cuts.size());
            const auto done = run_tasks(options_.work.workers, parts.size(), [&](std::size_t index) {
                parts[index] = std::make_unique<Part>(shape_);
                return parts[index]->read(cuts[index], cuts[index].size(), shape_, options_.work,
                                          in_one && bytes_ == 0 && options_.progress ? &report_part
                                                                                     : nullptr);
            });
            if (!done) {
                discard(options_.work.workers, std::move(parts), text.size());
                return done;
            }
            const auto open =
                std::ranges::find_if(parts, [](const auto& part) { return part->open_quote.has_value(); });
            const bool all_good = open == parts.end() && !parts.empty();
            if (open != parts.end())
                parts.erase(open + 1, parts.end());
            QUARRY_CHECK(append(parts, text));
            text.remove_prefix(bytes_ - (whole - text.size()));
            most = std::min(2 * most, 4 * threads);
            if (all_good)
                continue;
            // No cut, a wrong cut, or a quote that has no end at all. The text after it is read once by one
            // worker, at least as much as a part, so that many wrong cuts do not cost more and more.
            most = 1;
            std::vector<std::unique_ptr<Part>> next;
            next.push_back(std::make_unique<Part>(shape_));
            QUARRY_CHECK(next[0]->read(text, size, shape_, options_.work));
            if (const auto& line = next[0]->open_quote)
                return never_closed(line_ + *line);
            QUARRY_CHECK(append(next, text));
            text.remove_prefix(bytes_ - (whole - text.size()));
        }
        return {};
    }

    Result<CsvLoad> finish(std::string name, std::size_t blank) && {
        auto table = std::make_shared<Table>();
        table->name = std::move(name);
        table->columns = shape_.columns;
        table->data.assign(columns_.begin(), columns_.end());
        table->rows = rows_;
        QUARRY_CHECK(collect_statistics(*table, options_.work));
        bytes_ = 0; // the columns belong to the table now
        return CsvLoad{std::move(table), std::move(bad_), line_, blank + blank_};
    }

  private:
    /// The parts are the begin of `text`, which is all that was left.
    Result<void> append(const std::vector<std::unique_ptr<Part>>& parts, std::string_view text) {
        const std::size_t rows_before = rows_;
        const std::size_t bytes_before = bytes_;
        for (const auto& part : parts) {
            for (BadRow& bad : part->bad) {
                bad.line += line_;
                bad.begin += begin_ + bytes_;
                bad.end += begin_ + bytes_;
                bad_.push_back(std::move(bad));
            }
            line_ += part->lines;
            blank_ += part->blank;
            bytes_ += part->bytes;
            rows_ += part->loader.rows();
        }
        std::size_t expected = 0;
        if (rows_before == 0 && rows_ != 0 && bytes_ - bytes_before < text.size()) {
            // As many rows as the text will have if they stay as long. Later ones can be much longer, but a
            // row has at least one line.
            const std::string_view rest = text.substr(bytes_ - bytes_before);
            const double more = static_cast<double>(rows_) * static_cast<double>(rest.size()) /
                                static_cast<double>(bytes_ - bytes_before);
            expected = rows_ + static_cast<std::size_t>(
                                   std::min(more, static_cast<double>(rough_lines(rest))) * 1.02);
        }
        return run_tasks(options_.work.workers, columns_.size(), [&](std::size_t index) -> Result<void> {
            QUARRY_CHECK(options_.work.check());
            Column& column = *columns_[index];
            if (expected != 0)
                column.reserve(expected);
            for (const auto& part : parts)
                column.append(std::move(part->loader.column(index)));
            return {};
        });
    }

    const CsvShape& shape_;
    const CsvLoadOptions& options_;
    std::vector<std::shared_ptr<Column>> columns_;
    std::vector<BadRow> bad_;
    std::size_t rows_ = 0;
    std::size_t line_;
    std::size_t begin_;
    std::size_t blank_ = 0;
    std::size_t bytes_ = 0;
};

} // namespace

std::string excerpt(std::string_view text, std::size_t longest) {
    std::string result;
    bool cut = false;
    while (!text.empty()) {
        if (result.size() >= longest) {
            cut = true;
            break;
        }
        const std::size_t valid = std::min(utf8::find_invalid(text), longest);
        std::size_t end = valid;
        while (end > 0 && end < text.size() && utf8::continues(text[end]))
            --end;
        result += text.substr(0, end);
        text.remove_prefix(end);
        if (end == 0 && !text.empty()) {
            result += '?';
            text.remove_prefix(1);
        }
    }
    return cut ? result + "..." : result;
}

std::string BadRow::to_string() const {
    std::string result = std::format("line {}", line);
    if (!column.empty())
        result += std::format(", column {}", column);
    result += ": " + reason;
    if (!expected.empty())
        result += ", expected " + expected;
    if (!value.empty())
        result += std::format(" (the value is '{}')", value);
    if (!hint.empty())
        result += "; " + hint;
    return result;
}

Result<CsvShape> inspect_csv(std::string_view text, const CsvOptions& options) {
    CsvShape shape;
    shape.delimiter = options.delimiter ? *options.delimiter : find_delimiter(text);
    CsvReader reader(text, shape.delimiter);
    CsvRecord record;
    bool any = false;
    while (!any && reader.next(record))
        any = !is_blank(record);
    if (!any)
        return fail(ErrorCode::damaged, "the CSV file is empty");
    if (record.fields.size() > max_csv_columns) {
        return fail(ErrorCode::limit, std::format("the CSV file has more than {} columns", max_csv_columns));
    }
    shape.header = options.header ? *options.header : record.problem.empty() && looks_like_header(record);
    const std::vector<std::string> names = column_names(record, shape.header);
    std::vector<TypeGuess> guesses(names.size());
    const auto look = [&] {
        ++shape.sampled;
        // A record that is wrong is reported later and does not decide here.
        if (!record.problem.empty() || record.fields.size() != guesses.size())
            return;
        for (std::size_t index = 0; index < guesses.size(); ++index)
            guesses[index].add(record.fields[index]);
    };
    if (!shape.header)
        look();
    while (shape.sampled < csv_sample && reader.next(record)) {
        if (names.size() == 1 || !is_blank(record))
            look();
    }
    for (std::size_t index = 0; index < names.size(); ++index)
        shape.columns.push_back({names[index], guesses[index].type()});
    shape.guessed.assign(names.size(), true);
    return shape;
}

Result<CsvLoad> load_csv(std::string_view text, const CsvShape& shape, std::string name,
                         const CsvLoadOptions& options) {
    return guarded([&]() -> Result<CsvLoad> {
        CsvReader reader(text, shape.delimiter);
        CsvRecord record;
        std::size_t blank = 0;
        while (shape.header && reader.next(record)) {
            if (is_blank(record)) {
                ++blank;
                continue;
            }
            if (record.open_quote)
                return never_closed(*record.open_quote);
            if (record.problem.empty() && record.fields.size() == shape.columns.size())
                break;
            return fail(ErrorCode::damaged,
                        std::format("the header in line {} has {}, but there are {} columns", record.line,
                                    field_count(record.fields.size()), shape.columns.size()));
        }
        CsvLoading loading(shape, options, reader.lines(), text.size() - reader.rest().size());
        QUARRY_CHECK(loading.read(reader.rest()));
        return std::move(loading).finish(std::move(name), blank);
    });
}

} // namespace quarry::storage

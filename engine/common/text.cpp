#include "engine/common/text.hpp"

#include "engine/common/calendar.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <iterator>
#include <numeric>

namespace quarry {

namespace {

constexpr bool is_digit(char character) { return character >= '0' && character <= '9'; }
constexpr char lower(char character) {
    return character >= 'A' && character <= 'Z' ? static_cast<char>(character - 'A' + 'a') : character;
}

std::string_view trim(std::string_view text) {
    static constexpr std::string_view spaces = " \t\r\n\f\v";
    const std::size_t begin = text.find_first_not_of(spaces);
    if (begin == std::string_view::npos)
        return {};
    return text.substr(begin, text.find_last_not_of(spaces) - begin + 1);
}

template <class T>
Parsed<T> read_whole(std::string_view text) {
    const std::string_view digits = text.starts_with('+') ? text.substr(1) : text;
    T value = 0;
    const char* const begin = digits.data();
    const char* const end = begin + digits.size();
    const auto [stop, error] = std::from_chars(begin, end, value);
    if (digits.empty() || error == std::errc::invalid_argument || stop != end ||
        (digits.size() < text.size() && digits[0] == '-')) {
        if (text.find(' ') != std::string_view::npos)
            return std::unexpected("there is a space inside the number");
        return std::unexpected("this is no whole number");
    }
    if (error == std::errc::result_out_of_range)
        return std::unexpected("the number is too large for the type");
    return value;
}

template <class T>
Parsed<T> read_decimal(std::string_view text, const Type& type, ExtraDigits extra) {
    std::size_t at = 0;
    const bool negative = text.starts_with('-');
    if (negative || text.starts_with('+'))
        ++at;
    T value = 0;
    std::size_t before = 0; // digits before the point, without leading zeros
    std::size_t after = 0;
    bool any = false;
    bool point = false;
    bool up = false;
    // Never more than 38 digits, and up to 18 for a T with 64 bits, so nothing overflows.
    const auto push = [&](int digit) {
        if constexpr (std::is_same_v<T, Int128>) {
            value = checked_add(checked_multiply(value, 10).value_or(Int128()), digit).value_or(Int128());
        } else {
            value = value * 10 + digit;
        }
    };
    for (; at < text.size(); ++at) {
        const char character = text[at];
        if (character == '.' && !point) {
            point = true;
            continue;
        }
        if (!is_digit(character)) {
            if (text.find(' ') != std::string_view::npos)
                return std::unexpected("there is a space inside the number");
            return std::unexpected("this is no number");
        }
        any = true;
        const int digit = character - '0';
        if (!point) {
            if (before == 0 && digit == 0)
                continue;
            if (++before > std::size_t{type.width} - type.scale) {
                // The rest still has to be a number, or else the reason would be wrong.
                if (!std::ranges::all_of(text.substr(at), [](char c) { return is_digit(c) || c == '.'; })) {
                    return std::unexpected("this is no number");
                }
                return std::unexpected("the number is too large for the type");
            }
            push(digit);
        } else if (after < type.scale) {
            ++after;
            push(digit);
        } else {
            if (extra == ExtraDigits::refuse && digit != 0) {
                return std::unexpected("the number has more digits after the point than the type");
            }
            if (after++ == type.scale)
                up = digit >= 5;
        }
    }
    if (!any)
        return std::unexpected("this is no number");
    for (; after < type.scale; ++after)
        push(0);
    if constexpr (std::is_same_v<T, Int128>) {
        if (up)
            value = checked_add(value, 1).value_or(Int128());
        if (value >= power_of_ten(type.width))
            return std::unexpected("the number is too large for the type");
        return negative ? checked_negate(value).value_or(Int128()) : value;
    } else {
        value += up ? 1 : 0;
        if (value >= static_cast<std::int64_t>(power_of_ten(type.width).low())) {
            return std::unexpected("the number is too large for the type");
        }
        return negative ? -value : value;
    }
}

/// Reads up to `most` digits and moves on.
std::optional<std::uint32_t> read_digits(std::string_view& text, std::size_t least, std::size_t most) {
    std::uint32_t value = 0;
    std::size_t count = 0;
    while (count < most && count < text.size() && is_digit(text[count])) {
        value = value * 10 + static_cast<std::uint32_t>(text[count] - '0');
        ++count;
    }
    if (count < least)
        return std::nullopt;
    text.remove_prefix(count);
    return value;
}
bool skip(std::string_view& text, char character) {
    if (!text.starts_with(character))
        return false;
    text.remove_prefix(1);
    return true;
}

constexpr std::string_view no_date = "this is no date like 2026-12-31";
constexpr std::string_view no_timestamp = "this is no timestamp like 2026-12-31 23:59:59";

Parsed<std::int32_t> read_date(std::string_view& text, std::string_view reason) {
    const auto year = read_digits(text, 4, 4);
    const bool first = year && skip(text, '-');
    const auto month = first ? read_digits(text, 1, 2) : std::nullopt;
    const bool second = month && skip(text, '-');
    const auto day = second ? read_digits(text, 1, 2) : std::nullopt;
    if (!day)
        return std::unexpected(reason);
    if (*month < 1 || *month > 12)
        return std::unexpected("the month is not between 1 and 12");
    if (*year < 1)
        return std::unexpected("years begin with 0001");
    const std::uint32_t last = calendar::days_in_month(static_cast<std::int32_t>(*year), *month);
    if (*day < 1)
        return std::unexpected("days begin with 1");
    if (*day > last) {
        static constexpr std::array<std::string_view, 12> reasons = {
            "January has 31 days",   "February has 28 days in this year",
            "March has 31 days",     "April has 30 days",
            "May has 31 days",       "June has 30 days",
            "July has 31 days",      "August has 31 days",
            "September has 30 days", "October has 31 days",
            "November has 30 days",  "December has 31 days"};
        if (last == 29)
            return std::unexpected("February has 29 days in this year");
        return std::unexpected(reasons[*month - 1]);
    }
    return calendar::days_from({static_cast<std::int32_t>(*year), *month, *day});
}

Parsed<std::int64_t> read_timestamp(std::string_view text) {
    const auto day = read_date(text, no_timestamp);
    if (!day)
        return std::unexpected(day.error());
    const std::int64_t midnight = *day * calendar::microseconds_per_day;
    if (text.empty())
        return midnight;
    if (!skip(text, ' ') && !skip(text, 'T'))
        return std::unexpected(no_timestamp);
    const auto hour = read_digits(text, 1, 2);
    const bool first = hour && skip(text, ':');
    const auto minute = first ? read_digits(text, 2, 2) : std::nullopt;
    if (!minute)
        return std::unexpected(no_timestamp);
    std::uint32_t second = 0;
    std::int64_t fraction = 0;
    if (skip(text, ':')) {
        const auto seconds = read_digits(text, 2, 2);
        if (!seconds)
            return std::unexpected(no_timestamp);
        second = *seconds;
        if (skip(text, '.')) {
            const std::size_t before = text.size();
            const auto digits = read_digits(text, 1, 6);
            if (!digits)
                return std::unexpected(no_timestamp);
            fraction = *digits;
            for (std::size_t count = before - text.size(); count < 6; ++count)
                fraction *= 10;
            if (!text.empty() && is_digit(text[0]))
                return std::unexpected("a second has at most 6 digits after the point");
        }
    }
    if (!text.empty())
        return std::unexpected(no_timestamp);
    if (*hour > 23 || *minute > 59 || second > 59)
        return std::unexpected("this time does not exist");
    return midnight + ((*hour * 60LL + *minute) * 60 + second) * calendar::microseconds_per_second + fraction;
}

void write_date(std::string& out, std::int32_t days) {
    const calendar::Date date = calendar::date_from(days);
    std::format_to(std::back_inserter(out), "{:04}-{:02}-{:02}", date.year, date.month, date.day);
}

void write_timestamp(std::string& out, std::int64_t timestamp) {
    write_date(out, calendar::day_of(timestamp));
    const std::int64_t time = calendar::time_of(timestamp);
    const std::int64_t seconds = time / calendar::microseconds_per_second;
    std::format_to(std::back_inserter(out), " {:02}:{:02}:{:02}", seconds / 3'600, seconds / 60 % 60,
                   seconds % 60);
    if (const std::int64_t fraction = time % calendar::microseconds_per_second; fraction != 0) {
        std::string digits = std::format(".{:06}", fraction);
        digits.erase(digits.find_last_not_of('0') + 1);
        out += digits;
    }
}

void write_decimal(std::string& out, std::string digits, std::size_t scale) {
    if (scale == 0) {
        out += digits;
        return;
    }
    if (digits.starts_with('-')) {
        out += '-';
        digits.erase(0, 1);
    }
    if (digits.size() <= scale)
        digits.insert(0, scale + 1 - digits.size(), '0');
    digits.insert(digits.size() - scale, 1, '.');
    out += digits;
}

} // namespace

template <>
Parsed<std::uint8_t> read_value(std::string_view text, const Type& /*type*/, ExtraDigits /*extra*/) {
    const std::string word = lower_case(trim(text));
    for (const std::string_view yes : {"true", "t", "yes", "y", "1"}) {
        if (word == yes)
            return std::uint8_t{1};
    }
    for (const std::string_view no : {"false", "f", "no", "n", "0"}) {
        if (word == no)
            return std::uint8_t{0};
    }
    return std::unexpected("this is neither true nor false");
}

template <>
Parsed<std::int32_t> read_value(std::string_view text, const Type& type, ExtraDigits /*extra*/) {
    text = trim(text);
    if (!type.is(TypeId::date))
        return read_whole<std::int32_t>(text);
    const auto date = read_date(text, no_date);
    if (date && !text.empty())
        return std::unexpected(no_date);
    return date;
}

template <>
Parsed<std::int64_t> read_value(std::string_view text, const Type& type, ExtraDigits extra) {
    text = trim(text);
    if (type.is(TypeId::timestamp))
        return read_timestamp(text);
    if (type.is(TypeId::decimal))
        return read_decimal<std::int64_t>(text, type, extra);
    return read_whole<std::int64_t>(text);
}

template <>
Parsed<Int128> read_value(std::string_view text, const Type& type, ExtraDigits extra) {
    return read_decimal<Int128>(trim(text), type, extra);
}

template <>
Parsed<double> read_value(std::string_view text, const Type& /*type*/, ExtraDigits /*extra*/) {
    text = trim(text);
    if (text.starts_with('+') && !text.starts_with("+-"))
        text.remove_prefix(1);
    double value = 0;
    const char* const begin = text.data();
    const char* const end = begin + text.size();
    const auto [stop, error] = std::from_chars(begin, end, value);
    if (text.empty() || error == std::errc::invalid_argument || stop != end)
        return std::unexpected("this is no number");
    if (error == std::errc::result_out_of_range)
        return std::unexpected("the number is too large or too small for the type");
    return value;
}

template <>
Parsed<std::string_view> read_value(std::string_view text, const Type& /*type*/, ExtraDigits /*extra*/) {
    return text;
}

template <>
void write_value(std::string& out, const Type& /*type*/, const std::uint8_t& value) {
    out += value != 0 ? "true" : "false";
}
template <>
void write_value(std::string& out, const Type& type, const std::int32_t& value) {
    if (type.is(TypeId::date)) {
        write_date(out, value);
    } else {
        out += std::to_string(value);
    }
}
template <>
void write_value(std::string& out, const Type& type, const std::int64_t& value) {
    if (type.is(TypeId::timestamp)) {
        write_timestamp(out, value);
    } else {
        write_decimal(out, std::to_string(value), type.scale);
    }
}
template <>
void write_value(std::string& out, const Type& type, const Int128& value) {
    write_decimal(out, value.to_string(), type.scale);
}
template <>
void write_value(std::string& out, const Type& /*type*/, const double& value) {
    if (std::isnan(value)) {
        out += "nan";
        return;
    }
    std::array<char, 32> buffer{};
    const auto [end, error] = std::to_chars(buffer.data(), buffer.data() + buffer.size(), value);
    const std::string_view text(buffer.data(), static_cast<std::size_t>(end - buffer.data()));
    out += text;
    // A whole number still has to look like a DOUBLE.
    if (text.find_first_of(".ein") == std::string_view::npos)
        out += ".0";
}
template <>
void write_value(std::string& out, const Type& /*type*/, const std::string_view& value) {
    out += value;
}

std::string to_text(const Vector& vector, std::size_t row) {
    if (!vector.is_valid(row))
        return "NULL";
    std::string text;
    dispatch(vector.type().physical(),
             [&]<class T>() { write_value<T>(text, vector.type(), vector.at<T>(row)); });
    return text;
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

std::string lower_case(std::string_view text) {
    std::string result(text);
    std::ranges::transform(result, result.begin(), lower);
    return result;
}

bool same_name(std::string_view a, std::string_view b) { return std::ranges::equal(a, b, {}, lower, lower); }

std::string_view closest_name(std::string_view name, const std::vector<std::string_view>& candidates) {
    static constexpr std::size_t longest = 64;
    if (name.size() > longest)
        return {};
    std::string_view best;
    std::size_t best_distance = std::max<std::size_t>(name.size() / 2, 1) + 1;
    std::vector<std::size_t> distances;
    for (const std::string_view candidate : candidates) {
        if (candidate.size() > longest)
            continue;
        distances.resize(candidate.size() + 1);
        std::iota(distances.begin(), distances.end(), std::size_t{0});
        for (std::size_t row = 0; row < name.size(); ++row) {
            std::size_t diagonal = distances[0];
            distances[0] = row + 1;
            for (std::size_t column = 0; column < candidate.size(); ++column) {
                const std::size_t replaced =
                    diagonal + (lower(name[row]) == lower(candidate[column]) ? 0 : 1);
                diagonal = distances[column + 1];
                distances[column + 1] = std::min({replaced, diagonal + 1, distances[column] + 1});
            }
        }
        // A name that only lacks its prefix is a likely mistake too: discount for l_discount.
        std::size_t distance = distances.back();
        if (name.size() >= 4 && candidate.size() > name.size() &&
            same_name(candidate.substr(candidate.size() - name.size()), name)) {
            distance = 1;
        }
        if (distance < best_distance) {
            best_distance = distance;
            best = candidate;
        }
    }
    return best;
}

} // namespace quarry

#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

/// Dates are days and timestamps are microseconds since 1970-01-01. Years go
/// from 1 to 9999.
namespace quarry::calendar {

inline constexpr std::int64_t microseconds_per_second = 1'000'000;
inline constexpr std::int64_t microseconds_per_day = 86'400 * microseconds_per_second;

struct Date {
    std::int32_t year;
    std::uint32_t month;
    std::uint32_t day;
};

[[nodiscard]] constexpr std::int32_t days_from(Date date) {
    const std::chrono::sys_days days =
        std::chrono::year(date.year) / static_cast<int>(date.month) / static_cast<int>(date.day);
    return static_cast<std::int32_t>(days.time_since_epoch().count());
}
[[nodiscard]] constexpr Date date_from(std::int32_t days) {
    const std::chrono::year_month_day date{std::chrono::sys_days(std::chrono::days(days))};
    return {static_cast<int>(date.year()), static_cast<unsigned>(date.month()),
            static_cast<unsigned>(date.day())};
}
[[nodiscard]] constexpr std::uint32_t days_in_month(std::int32_t year, std::uint32_t month) {
    const std::chrono::year_month_day_last last =
        std::chrono::year(year) / static_cast<int>(month) / std::chrono::last;
    return static_cast<unsigned>(last.day());
}

inline constexpr std::int32_t first_day = days_from({1, 1, 1});
inline constexpr std::int32_t last_day = days_from({9999, 12, 31});

[[nodiscard]] constexpr std::optional<std::int32_t> checked_day(std::int64_t days) {
    if (days < first_day || days > last_day)
        return std::nullopt;
    return static_cast<std::int32_t>(days);
}

/// The day of a timestamp, also before 1970.
[[nodiscard]] constexpr std::int32_t day_of(std::int64_t timestamp) {
    const std::int64_t rest = timestamp % microseconds_per_day;
    return static_cast<std::int32_t>((timestamp - rest) / microseconds_per_day - (rest < 0 ? 1 : 0));
}
[[nodiscard]] constexpr std::int64_t time_of(std::int64_t timestamp) {
    return timestamp - day_of(timestamp) * microseconds_per_day;
}

/// Goes to the last day of the month if the day does not exist there.
[[nodiscard]] constexpr std::optional<std::int64_t> add_months(std::int64_t timestamp, std::int64_t months) {
    const Date date = date_from(day_of(timestamp));
    if (months < -200'000 || months > 200'000)
        return std::nullopt;
    const std::int64_t all = std::int64_t{date.year} * 12 + date.month - 1 + months;
    if (all < 12 || all >= std::int64_t{10'000} * 12)
        return std::nullopt;
    const auto year = static_cast<std::int32_t>(all / 12);
    const auto month = static_cast<std::uint32_t>(all % 12 + 1);
    const std::uint32_t last = days_in_month(year, month);
    return days_from({year, month, date.day < last ? date.day : last}) * microseconds_per_day +
           time_of(timestamp);
}

} // namespace quarry::calendar

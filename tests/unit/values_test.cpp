#include "engine/common/arithmetic.hpp"
#include "engine/common/calendar.hpp"
#include "engine/common/column.hpp"
#include "engine/common/text.hpp"
#include "engine/common/utf8.hpp"

#include <catch2/catch_test_macros.hpp>

#include <limits>
#include <string>
#include <vector>

using namespace quarry;

namespace {

constexpr Type integer{TypeId::integer};
constexpr Type bigint{TypeId::bigint};
constexpr Type real{TypeId::real};
constexpr Type date{TypeId::date};
constexpr Type timestamp{TypeId::timestamp};
constexpr Type varchar{TypeId::varchar};

/// Reads a text and writes the value again, or gives the reason in angle brackets.
std::string round_trip(std::string_view text, const Type& type, ExtraDigits extra = ExtraDigits::round) {
    return dispatch(type.physical(), [&]<class T>() -> std::string {
        const auto value = read_value<T>(text, type, extra);
        if (!value)
            return "<" + std::string(value.error()) + ">";
        std::string result;
        write_value<T>(result, type, *value);
        return result;
    });
}

} // namespace

TEST_CASE("types have names", "[types]") {
    CHECK(Type::from_name("decimal", {15, 2})->to_string() == "DECIMAL(15,2)");
    CHECK(Type::from_name("numeric", {5})->to_string() == "DECIMAL(5,0)");
    CHECK(Type::from_name("decimal", {})->to_string() == "DECIMAL(18,3)");
    CHECK(Type::from_name("text", {})->to_string() == "VARCHAR");
    CHECK(Type::from_name("decimal", {39, 0}).error().code == ErrorCode::binding);
    CHECK(Type::from_name("decimal", {3, 4}).error().code == ErrorCode::binding);
    CHECK(Type::from_name("varchar", {10}).error().code == ErrorCode::unsupported);
    CHECK(Type::from_name("smallint", {}).error().hint == "use INTEGER");
    CHECK(Type::decimal(18, 2).physical() == PhysicalType::int64);
    CHECK(Type::decimal(19, 2).physical() == PhysicalType::int128);
}

TEST_CASE("whole numbers as text", "[text]") {
    CHECK(round_trip("-2147483648", integer) == "-2147483648");
    CHECK(round_trip(" +7 ", integer) == "7");
    CHECK(round_trip("2147483648", integer) == "<the number is too large for the type>");
    CHECK(round_trip("2147483648", bigint) == "2147483648");
    CHECK(round_trip("12 884", integer) == "<there is a space inside the number>");
    for (const char* wrong : {"", "-", "+-1", "1.5", "n/a", "0x10"})
        CHECK(round_trip(wrong, integer) == "<this is no whole number>");
}

TEST_CASE("decimals as text", "[text]") {
    const Type money = Type::decimal(5, 2);
    CHECK(round_trip("1", money) == "1.00");
    CHECK(round_trip("-.5", money) == "-0.50");
    CHECK(round_trip("0001.5", money) == "1.50");
    CHECK(round_trip("999.99", money) == "999.99");
    CHECK(round_trip("1.005", money) == "1.01");
    CHECK(round_trip("-1.005", money) == "-1.01");
    CHECK(round_trip("1.0049999", money) == "1.00");
    CHECK(round_trip("999.995", money) == "<the number is too large for the type>");
    CHECK(round_trip("1000", money) == "<the number is too large for the type>");
    CHECK(round_trip("1000x", money) == "<this is no number>");
    CHECK(round_trip("1.230", money, ExtraDigits::refuse) == "1.23");
    CHECK(round_trip("1.234", money, ExtraDigits::refuse) ==
          "<the number has more digits after the point than the type>");
    for (const char* wrong : {"", ".", "-", "1.2.3", "1e3", "--1"})
        CHECK(round_trip(wrong, money) == "<this is no number>");

    const std::string widest(38, '9');
    CHECK(round_trip(widest, Type::decimal(38, 0)) == widest);
    CHECK(round_trip("-0." + widest, Type::decimal(38, 38)) == "-0." + widest);
    CHECK(round_trip(widest + "0", Type::decimal(38, 0)) == "<the number is too large for the type>");
    CHECK(round_trip("0." + widest + "5", Type::decimal(38, 38)) == "<the number is too large for the type>");
}

TEST_CASE("doubles as text", "[text]") {
    CHECK(round_trip("1", real) == "1.0");
    CHECK(round_trip("0.1", real) == "0.1");
    CHECK(round_trip("1e300", real) == "1e+300");
    CHECK(round_trip("-inf", real) == "-inf");
    CHECK(round_trip("nan", real) == "nan");
    CHECK(round_trip("1e999", real) == "<the number is too large or too small for the type>");
    CHECK(round_trip("1x", real) == "<this is no number>");
}

TEST_CASE("dates and timestamps as text", "[text]") {
    CHECK(round_trip("1970-01-01", date) == "1970-01-01");
    CHECK(round_trip("2024-2-9", date) == "2024-02-09");
    CHECK(round_trip("0001-01-01", date) == "0001-01-01");
    CHECK(round_trip("9999-12-31", date) == "9999-12-31");
    CHECK(round_trip("2024-02-29", date) == "2024-02-29");
    CHECK(round_trip("2023-02-29", date) == "<February has 28 days in this year>");
    CHECK(round_trip("2024-02-30", date) == "<February has 29 days in this year>");
    CHECK(round_trip("2026-10-32", date) == "<October has 31 days>");
    CHECK(round_trip("2026-13-01", date) == "<the month is not between 1 and 12>");
    CHECK(round_trip("0000-01-01", date) == "<years begin with 0001>");
    for (const char* wrong : {"", "2026", "26-01-01", "2026-01-01x", "2026/01/01", "2026-01-01 10:00"})
        CHECK(round_trip(wrong, date) == "<this is no date like 2026-12-31>");

    CHECK(round_trip("2026-12-31", timestamp) == "2026-12-31 00:00:00");
    CHECK(round_trip("2026-12-31T23:59", timestamp) == "2026-12-31 23:59:00");
    CHECK(round_trip("1969-12-31 23:59:59.5", timestamp) == "1969-12-31 23:59:59.5");
    CHECK(round_trip("1900-01-01 00:00:00.000001", timestamp) == "1900-01-01 00:00:00.000001");
    CHECK(round_trip("2026-12-31 24:00", timestamp) == "<this time does not exist>");
    CHECK(round_trip("2026-12-31 10", timestamp) == "<this is no timestamp like 2026-12-31 23:59:59>");
    CHECK(round_trip("2026-12-31 10:00:00.1234567", timestamp) ==
          "<a second has at most 6 digits after the point>");
    CHECK(round_trip("2026-12-31 10:00:00Z", timestamp) == "<this is no timestamp like 2026-12-31 23:59:59>");
}

TEST_CASE("months end on their last day", "[calendar]") {
    const auto add = [](std::string_view text, std::int64_t months) {
        const auto moved = calendar::add_months(*read_value<std::int64_t>(text, timestamp), months);
        std::string result = "none";
        if (moved) {
            result.clear();
            write_value<std::int64_t>(result, timestamp, *moved);
        }
        return result;
    };
    CHECK(add("2024-01-31", 1) == "2024-02-29 00:00:00");
    CHECK(add("2024-03-31 10:00", -1) == "2024-02-29 10:00:00");
    CHECK(add("1969-12-31 23:00", -12) == "1968-12-31 23:00:00");
    CHECK(add("9999-12-01", 1) == "none");
    CHECK(add("0001-01-31", -1) == "none");
    CHECK(add("2024-01-31", std::numeric_limits<std::int64_t>::max()) == "none");
}

TEST_CASE("arithmetic says when it does not fit", "[arithmetic]") {
    constexpr auto low = std::numeric_limits<std::int64_t>::min();
    constexpr auto high = std::numeric_limits<std::int64_t>::max();
    std::int64_t result = 0;
    CHECK(arithmetic::add(high, std::int64_t{1}, result));
    CHECK(arithmetic::add(low, std::int64_t{-1}, result));
    CHECK_FALSE(arithmetic::add(high, low, result));
    CHECK(result == -1);
    CHECK(arithmetic::subtract(std::int64_t{0}, low, result));
    CHECK_FALSE(arithmetic::subtract(std::int64_t{-1}, low, result));
    CHECK(result == high);
    CHECK(arithmetic::multiply(low, std::int64_t{-1}, result));
    CHECK(arithmetic::multiply(std::int64_t{4'294'967'296}, std::int64_t{2'147'483'648}, result));
    CHECK_FALSE(arithmetic::multiply(std::int64_t{4'294'967'296}, -std::int64_t{2'147'483'648}, result));
    CHECK(result == low);
    std::int32_t small = 0;
    CHECK(arithmetic::multiply(std::int32_t{65'536}, std::int32_t{32'768}, small));
    CHECK_FALSE(arithmetic::multiply(std::int32_t{-65'536}, std::int32_t{32'768}, small));
}

TEST_CASE("UTF-8", "[text]") {
    CHECK(utf8::length("h\xc3\xa9llo") == 5);
    CHECK(utf8::find_invalid("h\xc3\xa9llo \xf0\x9f\x8e\xbb") == 11);
    for (const char* wrong :
         {"\x80", "\xc3", "\xc0\x80", "\xe0\x80\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xff"})
        CHECK(utf8::find_invalid(wrong) == 0);
}

TEST_CASE("the closest name", "[text]") {
    CHECK(closest_name("realese_year", {"track_id", "title", "release_year"}) == "release_year");
    CHECK(closest_name("DISCOUNT", {"l_quantity", "l_discount"}) == "l_discount");
    CHECK(closest_name("x", {"title", "artist"}).empty());
    CHECK(closest_name("a", {}).empty());
}

TEST_CASE("columns grow and give parts of themselves", "[vector]") {
    const auto column = std::make_shared<Column>(varchar);
    column->append_value<std::string_view>("a");
    column->append_null();
    column->append(Vector::text("constant"), SelectionVector::all(2));
    column->append(Column::slice(column, 0, 2), SelectionVector::of({1, 0}).part(1, 1));
    REQUIRE(column->size() == 5);
    std::string all;
    const Vector whole = Column::slice(column, 0, 5);
    for (std::size_t row = 0; row < 5; ++row)
        all += to_text(whole, row) + ";";
    CHECK(all == "a;NULL;constant;constant;a;");
    const Vector part = Column::slice(column, 1, 2);
    CHECK_FALSE(part.is_valid(0));
    CHECK(to_text(part, 1) == "constant");
    const std::vector<std::uint32_t> order = {4, 1};
    const Vector picked = Column::gather(column, order);
    CHECK(to_text(picked, 0) == "a");
    CHECK_FALSE(picked.is_valid(1));
}

TEST_CASE("texts that are equal are in memory once", "[vector]") {
    TextArena arena;
    std::vector<std::string> texts;
    for (char letter = 'a'; letter <= 'z'; ++letter)
        texts.push_back(std::string(5'000, 'x') + letter);
    for (std::size_t row = 0; row < 26'000; ++row)
        REQUIRE(arena.add(texts[row % 26]) == texts[row % 26]);
    CHECK(arena.bytes() == 130'026); // the same ones in any order
    for (std::size_t row = 0; row < 1'000; ++row)
        CHECK(arena.add("short") == "short");
    CHECK(arena.bytes() == 130'031); // neighbours
    std::vector<std::string_view> added;
    for (std::size_t row = 0; row < 5'000; ++row)
        added.push_back(arena.add(std::string(100, 'y') + std::to_string(row)));
    for (std::size_t row = 0; row < 5'000; ++row)
        REQUIRE(added[row] == std::string(100, 'y') + std::to_string(row));
}

TEST_CASE("selections", "[vector]") {
    const SelectionVector all = SelectionVector::all(5);
    CHECK(all.where([](std::size_t) { return true; }).is_all());
    const SelectionVector odd = all.where([](std::size_t row) { return row % 2 == 1; });
    REQUIRE(odd.count() == 2);
    CHECK(odd[0] == 1);
    CHECK(odd[1] == 3);
    CHECK(odd.where([](std::size_t row) { return row > 1; }).count() == 1);
    CHECK(all.part(3, 2)[1] == 4);
    CHECK(odd.part(1, 0).empty());
}

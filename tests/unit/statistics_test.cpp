#include "engine/storage/catalogue.hpp"
#include "engine/storage/statistics.hpp"
#include "random_values.hpp"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <map>
#include <vector>

using namespace quarry;
using namespace quarry::storage;
using namespace quarry::test;

namespace {

Table table_of(std::shared_ptr<const Column> column) {
    Table table;
    table.columns = {{"x", column->type()}};
    table.rows = column->size();
    table.data = {std::move(column)};
    REQUIRE(collect_statistics(table));
    return table;
}

Table table_of(const std::vector<std::int64_t>& values) {
    auto column = std::make_shared<Column>(Type{TypeId::bigint});
    for (const std::int64_t value : values)
        column->append_value(value);
    return table_of(std::move(column));
}

const std::vector<std::int64_t>& numbers(const std::shared_ptr<const Column>& column) {
    return column->values<std::int64_t>();
}

} // namespace

TEST_CASE("different values are counted within the documented error") {
    double squares = 0;
    std::size_t tries = 0;
    for (const std::size_t count :
         std::initializer_list<std::size_t>{0, 1, 10, 100, 1'000, 5'000, 20'000, 100'000, 1'000'000}) {
        for (std::uint64_t seed = 0; seed < 5; ++seed) {
            DistinctCounter counter;
            for (std::size_t value = 0; value < count; ++value) {
                counter.add(hash(value * 3 + (seed << 40U)));
                if (value % 3 == 0) // a second time changes nothing
                    counter.add(hash(value * 3 + (seed << 40U)));
            }
            const auto exact = static_cast<double>(count);
            const auto estimate = static_cast<double>(counter.estimate());
            CAPTURE(count, seed, estimate);
            CHECK(std::abs(estimate - exact) <= std::max(1.0, exact * 0.065)); // four times the usual error
            if (count >= 1'000) {
                squares += std::pow((estimate - exact) / exact, 2);
                ++tries;
            }
        }
    }
    CHECK(std::sqrt(squares / static_cast<double>(tries)) < 0.02);
}

TEST_CASE("small tables have exact statistics") {
    std::vector<std::int64_t> values;
    for (std::int64_t value = 0; value < 1'000; ++value)
        values.push_back(value % 10 == 0 ? 7 : value);
    const Table table = table_of(values);
    const ColumnStatistics& statistics = table.statistics->columns[0];
    CHECK(statistics.nulls == 0);
    CHECK(statistics.sampled == 1'000);
    REQUIRE(statistics.common->size() == 1); // 7 is there 101 times
    CHECK(numbers(statistics.common)[0] == 7);
    CHECK(statistics.common_counts == std::vector<std::uint32_t>{101});
    std::ranges::sort(values);
    REQUIRE(statistics.histogram->size() == histogram_parts + 1);
    for (std::size_t part = 0; part < histogram_parts; ++part)
        CHECK(numbers(statistics.histogram)[part] == values[part * 1'000 / histogram_parts]);
    CHECK(numbers(statistics.histogram).back() == 999);
}

TEST_CASE("few different values are all listed") {
    const Table table = table_of(std::vector<std::int64_t>{3, 1, 2, 3, 3, 2});
    const ColumnStatistics& statistics = table.statistics->columns[0];
    CHECK(statistics.distinct == 3);
    CHECK(numbers(statistics.common) == std::vector<std::int64_t>{3, 2, 1});
    CHECK(statistics.common_counts == std::vector<std::uint32_t>{3, 2, 1});
}

TEST_CASE("a histogram of a sample is within the documented error") {
    static constexpr std::size_t rows = 300'000;
    Random random(11);
    std::vector<std::int64_t> values(rows);
    for (std::int64_t& value : values) { // small numbers are much more frequent
        const auto part = static_cast<std::int64_t>(random() % 1'000);
        value = part * part * part + static_cast<std::int64_t>(random() % 1'000);
    }
    const Table table = table_of(values);
    const auto& bounds = numbers(table.statistics->columns[0].histogram);
    std::ranges::sort(values);
    REQUIRE(bounds.size() == histogram_parts + 1);
    CHECK(bounds.front() == values.front());
    CHECK(bounds.back() == values.back());
    CHECK(std::ranges::is_sorted(bounds));
    double worst = 0;
    for (std::size_t part = 1; part < histogram_parts; ++part) {
        const auto below = std::ranges::lower_bound(values, bounds[part]) - values.begin();
        const double share = static_cast<double>(below) / rows;
        worst = std::max(worst, std::abs(share - static_cast<double>(part) / histogram_parts));
    }
    CHECK(worst < 0.0157); // four times 0.5 / sqrt(16384)
}

TEST_CASE("the most common values of a sample are within the documented error") {
    static constexpr std::size_t rows = 300'000;
    Random random(12);
    std::map<std::int64_t, std::size_t> exact;
    std::vector<std::int64_t> values(rows);
    for (std::int64_t& value : values) {
        const std::uint64_t dice = random() % 100;
        value = dice < 30 ? 1 : dice < 40 ? 2 : dice < 45 ? 3 : static_cast<std::int64_t>(random() >> 1U);
        ++exact[value];
    }
    const Table table = table_of(values);
    const ColumnStatistics& statistics = table.statistics->columns[0];
    REQUIRE(statistics.common->size() == 3);
    CHECK(numbers(statistics.common) == std::vector<std::int64_t>{1, 2, 3});
    for (std::size_t index = 0; index < 3; ++index) {
        const double share = static_cast<double>(statistics.common_counts[index]) / statistics.sampled;
        const double right = static_cast<double>(exact[numbers(statistics.common)[index]]) / rows;
        CHECK(std::abs(share - right) < 0.0157);
    }
}

TEST_CASE("statistics know nulls, NaN and both zeros") {
    const auto column = std::make_shared<Column>(Type{TypeId::real});
    for (const double value : {0.0, -0.0, std::nan(""), -std::nan(""), 1.0})
        column->append_value(value);
    column->append_null();
    const Table table = table_of(column);
    const ColumnStatistics& statistics = table.statistics->columns[0];
    CHECK(statistics.nulls == 1);
    CHECK(statistics.distinct == 3);
    CHECK(statistics.histogram->values<double>().front() == 0);
    CHECK(std::isnan(statistics.histogram->values<double>().back()));
    CHECK(statistics.common_counts == std::vector<std::uint32_t>{2, 2, 1});
}

TEST_CASE("a sample of nulls says nothing about the few values") {
    // Rows of the sample are not known before, so all but a few have to be null.
    static constexpr std::size_t rows = 400'000;
    std::size_t empty = 0;
    for (std::size_t place = 0; place < 20; ++place) {
        const auto column = std::make_shared<Column>(Type{TypeId::bigint});
        for (std::size_t row = 0; row < rows; ++row) {
            if (row == rows - 1 - place * 7) {
                column->append_value(std::int64_t{7});
            } else {
                column->append_null();
            }
        }
        const Table table = table_of(column);
        const ColumnStatistics& statistics = table.statistics->columns[0];
        CHECK(statistics.distinct == 1);
        CHECK(statistics.histogram->size() == (statistics.sampled == 0 ? 0 : histogram_parts + 1));
        empty += statistics.sampled == 0 ? 1 : 0;
    }
    CHECK(empty > 0);
}

TEST_CASE("long texts in the sample stay different") {
    const auto column = std::make_shared<Column>(Type{TypeId::varchar});
    const std::string same(200, 'x');
    for (const std::string& text : {same + "a", same + "b", same + "b", std::string("c"), std::string("c")})
        column->append_value(std::string_view(text));
    const Table table = table_of(column);
    const ColumnStatistics& statistics = table.statistics->columns[0];
    REQUIRE(statistics.common->size() == 1);
    CHECK(statistics.common->values<std::string_view>()[0] == "c");
    CHECK(statistics.histogram->values<std::string_view>().back() == std::string(64, 'x'));
}

TEST_CASE("statistics of every type and shape hold together") {
    Random random(13);
    for (const Type& type : all_types) {
        for (const Shape shape : all_shapes) {
            for (const Nulls nulls : all_nulls) {
                const auto column = random_column(random, type, shape, nulls, 3'000);
                const Table table = table_of(column);
                const ColumnStatistics& statistics = table.statistics->columns[0];
                CAPTURE(type.to_string(), static_cast<int>(shape), static_cast<int>(nulls));
                const std::uint64_t values = table.rows - statistics.nulls;
                CHECK(statistics.sampled == values);
                CHECK(statistics.distinct <= values);
                CHECK((statistics.distinct == 0) == (values == 0));
                REQUIRE(statistics.histogram->size() == (values == 0 ? 0 : histogram_parts + 1));
                for (std::size_t part = 1; part < statistics.histogram->size(); ++part)
                    REQUIRE((statistics.histogram->order_of(part - 1, part) <= 0));
                CHECK(statistics.common->size() == statistics.common_counts.size());
                CHECK(statistics.common->size() <= most_common_values);
            }
        }
    }
}

TEST_CASE("texts are cut between characters") {
    CHECK(cut_text("abc", 3) == "abc");
    CHECK(cut_text("a\xc3\xbc", 2) == "a");
    CHECK(cut_text("\xf0\x9f\x8e\xb5", 3).empty());
}

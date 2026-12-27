#include "engine/storage/statistics.hpp"

#include "engine/common/bytes.hpp"
#include "engine/common/utf8.hpp"
#include "engine/common/values.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <optional>
#include <type_traits>
#include <utility>

namespace quarry::storage {

namespace {

/// Texts of the sample have to outlive the chunk.
template <class T>
using Kept = std::conditional_t<std::is_same_v<T, std::string_view>, std::string, T>;

/// A value for the sample. Of a long text it has what can be in a histogram, one
/// character more, and the hash, so that different texts stay different.
template <class T>
Kept<T> keep(const T& value, std::uint64_t hash) {
    if constexpr (std::is_same_v<T, std::string_view>) {
        static constexpr std::size_t kept = statistics_text + 4;
        std::string result(value.substr(0, kept));
        if (value.size() > kept)
            put(result, hash);
        return result;
    } else {
        return value;
    }
}

// Only additions, multiplications and square roots, which give the same bits on
// every machine. A logarithm would not.

/// Sum of x^(2^k) * 2^(k-1), plus x.
double sigma(double x) {
    if (x == 1)
        return std::numeric_limits<double>::infinity();
    double power = 1;
    double sum = x;
    double before = 0;
    do {
        x *= x;
        before = sum;
        sum += x * power;
        power += power;
    } while (sum != before);
    return sum;
}
double tau(double x) {
    if (x == 0 || x == 1)
        return 0;
    double power = 1;
    double sum = 1 - x;
    double before = 0;
    do {
        x = std::sqrt(x);
        before = sum;
        power *= 0.5;
        sum -= (1 - x) * (1 - x) * power;
    } while (sum != before);
    return sum / 3;
}

} // namespace

void DistinctCounter::add(std::uint64_t hash) {
    // Once more, because the first bits have to be as good as random.
    hash = mix(hash, 0x9fb2'1c65'1e98'df25U);
    const auto index = static_cast<std::size_t>(hash >> (64U - bits));
    const auto zeros = std::min(std::countl_zero(hash << bits), 64 - static_cast<int>(bits));
    registers_[index] = std::max(registers_[index], static_cast<std::uint8_t>(zeros + 1));
}

std::uint64_t DistinctCounter::estimate() const {
    static constexpr std::size_t most = 64 - bits;
    std::array<std::uint32_t, most + 2> counts{};
    for (const std::uint8_t value : registers_)
        ++counts[value];
    const auto size = static_cast<double>(registers_.size());
    double sum = size * tau(1 - counts[most + 1] / size);
    for (std::size_t value = most; value >= 1; --value)
        sum = 0.5 * (sum + counts[value]);
    sum += size * sigma(counts[0] / size);
    static constexpr double factor = 0.721'347'520'444'481'7; // 1 / (2 ln 2)
    return static_cast<std::uint64_t>(std::llround(factor * size * size / sum));
}

std::string_view cut_text(std::string_view text, std::size_t most) {
    if (text.size() <= most)
        return text;
    while (most > 0 && utf8::continues(text[most]))
        --most;
    return text.substr(0, most);
}

class StatisticsCollector::ColumnCollector {
  public:
    explicit ColumnCollector(Type type) : type_(type) {}
    ColumnCollector(const ColumnCollector&) = delete;
    ColumnCollector(ColumnCollector&&) = delete;
    ColumnCollector& operator=(const ColumnCollector&) = delete;
    ColumnCollector& operator=(ColumnCollector&&) = delete;
    virtual ~ColumnCollector() = default;

    /// `places` has where the row goes in the sample and its number in the chunk.
    virtual void add(const Vector& vector, const SelectionVector& selection,
                     const std::vector<std::pair<std::uint32_t, std::uint32_t>>& places) = 0;
    [[nodiscard]] virtual ColumnStatistics finish() const = 0;

    template <class T>
    class Of;

  protected:
    Type type_;
};

template <class T>
class StatisticsCollector::ColumnCollector::Of : public ColumnCollector {
  public:
    using ColumnCollector::ColumnCollector;

    void add(const Vector& vector, const SelectionVector& selection,
             const std::vector<std::pair<std::uint32_t, std::uint32_t>>& places) override {
        selection.for_each([&](std::size_t row) {
            if (!vector.is_valid(row)) {
                ++nulls_;
                return;
            }
            const T& value = vector.at<T>(row);
            counter_.add(hash(value));
            if (!smallest_ || order<T>(value, T(*smallest_)) < 0)
                smallest_ = Kept<T>(value);
            if (!largest_ || order<T>(value, T(*largest_)) > 0)
                largest_ = Kept<T>(value);
            ++values_;
        });
        for (const auto& [place, row] : places) {
            if (place >= sample_.size())
                sample_.resize(place + 1);
            sample_[place].reset();
            if (vector.is_valid(row)) {
                const T& value = vector.at<T>(row);
                sample_[place] = keep<T>(value, hash(value));
            }
        }
    }

    [[nodiscard]] ColumnStatistics finish() const override {
        ColumnStatistics result;
        result.nulls = nulls_;
        result.distinct = std::min(counter_.estimate(), values_);
        const auto histogram = std::make_shared<Column>(type_);
        const auto common = std::make_shared<Column>(type_);
        result.histogram = histogram;
        result.common = common;
        if (!smallest_ || !largest_)
            return result;
        std::vector<T> sorted;
        for (const auto& value : sample_) {
            if (value)
                sorted.push_back(*value);
        }
        std::ranges::stable_sort(sorted, [](const T& a, const T& b) { return order<T>(a, b) < 0; });
        result.sampled = static_cast<std::uint32_t>(sorted.size());
        if (sorted.empty())
            return result; // all rows of the sample are null, so nothing is known about the others
        append(*histogram, T(*smallest_));
        for (std::size_t part = 1; part < histogram_parts; ++part)
            append(*histogram, sorted[part * sorted.size() / histogram_parts]);
        append(*histogram, T(*largest_));
        add_common(result, *common, sorted);
        return result;
    }

  private:
    static void append(Column& column, T value) {
        if constexpr (std::is_same_v<T, std::string_view>)
            value = cut_text(value, statistics_text);
        column.append_value(value);
    }

    /// Runs of equal values in the sorted sample.
    void add_common(ColumnStatistics& result, Column& common, const std::vector<T>& sorted) const {
        struct Run {
            std::size_t begin;
            std::size_t count;
        };
        std::vector<Run> runs;
        for (std::size_t begin = 0; begin < sorted.size();) {
            std::size_t end = begin + 1;
            while (end < sorted.size() && equal<T>(sorted[begin], sorted[end]))
                ++end;
            runs.push_back({begin, end - begin});
            begin = end;
        }
        std::ranges::stable_sort(runs, std::ranges::greater{}, &Run::count);
        const bool all = runs.size() <= most_common_values && values_ == sorted.size();
        for (const Run& run : runs) {
            if (common.size() == most_common_values)
                break;
            // A quarter more than the average, and not by chance alone.
            const bool often = run.count > 1 && run.count * 4 * std::max<std::uint64_t>(result.distinct, 1) >
                                                    sorted.size() * std::uint64_t{5};
            if (!often && !all)
                break;
            if constexpr (std::is_same_v<T, std::string_view>) {
                if (sorted[run.begin].size() > statistics_text)
                    continue;
            }
            common.append_value(sorted[run.begin]);
            result.common_counts.push_back(static_cast<std::uint32_t>(run.count));
        }
    }

    DistinctCounter counter_;
    std::uint64_t nulls_ = 0;
    std::uint64_t values_ = 0;
    std::optional<Kept<T>> smallest_;
    std::optional<Kept<T>> largest_;
    std::vector<std::optional<Kept<T>>> sample_; // of rows, so nulls are in it
};

StatisticsCollector::StatisticsCollector(const std::vector<Type>& types) {
    columns_.reserve(types.size());
    for (const Type& type : types) {
        dispatch(type.physical(),
                 [&]<class T>() { columns_.push_back(std::make_unique<ColumnCollector::Of<T>>(type)); });
    }
}

StatisticsCollector::~StatisticsCollector() = default;

StatisticsCollector::Places StatisticsCollector::choose(const SelectionVector& selection) {
    // Every row has the same chance to be in the sample at the end (algorithm R).
    Places places;
    selection.for_each([&](std::size_t row) {
        std::uint64_t place = rows_++;
        if (place >= statistics_sample) {
            random_ += 0x9e37'79b9'7f4a'7c15U;
            place = multiply_words(mix(random_, 0x2545'f491'4f6c'dd1dU), rows_).high;
        }
        if (place < statistics_sample)
            places.emplace_back(static_cast<std::uint32_t>(place), static_cast<std::uint32_t>(row));
    });
    return places;
}

void StatisticsCollector::add(const DataChunk& chunk) {
    const Places places = choose(chunk.selection);
    for (std::size_t index = 0; index < columns_.size(); ++index)
        columns_[index]->add(chunk.columns[index], chunk.selection, places);
}

Result<void> StatisticsCollector::add(std::size_t count, const std::function<DataChunk(std::size_t)>& chunk,
                                      const WorkOptions& work) {
    std::vector<Places> places;
    places.reserve(count);
    for (std::size_t number = 0; number < count; ++number)
        places.push_back(choose(chunk(number).selection));
    return run_tasks(work.workers, columns_.size(), [&](std::size_t index) -> Result<void> {
        for (std::size_t number = 0; number < count; ++number) {
            QUARRY_CHECK(work.check());
            const DataChunk rows = chunk(number);
            columns_[index]->add(rows.columns[index], rows.selection, places[number]);
        }
        return {};
    });
}

StatisticsPtr StatisticsCollector::finish() const {
    auto result = std::make_shared<TableStatistics>();
    result->columns.reserve(columns_.size());
    for (const auto& column : columns_)
        result->columns.push_back(column->finish());
    return result;
}

} // namespace quarry::storage

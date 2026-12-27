#include "engine/api/sample.hpp"

#include "engine/common/calendar.hpp"
#include "engine/common/guard.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

namespace quarry {

namespace {

constexpr std::uint64_t station_count = 40;
constexpr std::uint64_t track_count = 30'000;
constexpr std::uint64_t new_track_count = 630; // the last ones, from the last year
constexpr std::uint64_t play_count = 600'000;
constexpr std::int32_t last_year = 2026;

/// The generator "splitmix64" of S. Vigna. Only whole numbers are used, so every compiler gives the same.
class Random {
  public:
    explicit Random(std::uint64_t seed) : state_(seed) {}

    /// From 0 to count - 1.
    std::uint64_t below(std::uint64_t count) {
        state_ += 0x9e3779b97f4a7c15U;
        std::uint64_t value = state_;
        value = (value ^ (value >> 30U)) * 0xbf58476d1ce4e5b9U;
        value = (value ^ (value >> 27U)) * 0x94d049bb133111ebU;
        return ((value ^ (value >> 31U)) >> 32U) * count >> 32U;
    }
    /// The same, but small numbers come more often.
    std::uint64_t often_small(std::uint64_t count) { return below(count) * below(count) / count; }
    bool percent(std::uint64_t chance) { return below(100) < chance; }
    template <std::size_t count>
    std::string_view one_of(const std::array<std::string_view, count>& list) {
        return list[static_cast<std::size_t>(below(count))];
    }

  private:
    std::uint64_t state_;
};

constexpr auto regions = std::to_array<std::string_view>({"Coast", "Valley", "Plain", "Hills", "Islands"});
constexpr auto places = std::to_array<std::string_view>(
    {"Aldermoor", "Brinewick", "Cinderby", "Dunhollow", "Elmsreach", "Fernleigh", "Gullhaven", "Harrowmere"});
constexpr auto kinds = std::to_array<std::string_view>({"FM", "Radio", "Waves", "One", "Tonight"});
constexpr auto genres =
    std::to_array<std::string_view>({"folk", "jazz", "rock", "electronic", "classical", "soul", "ambient"});
/// The first ones are in more credits.
constexpr auto instruments = std::to_array<std::string_view>(
    {"vocals", "guitar", "drums", "bass", "piano", "synthesizer", "violin", "saxophone", "cello", "trumpet",
     "clarinet", "accordion", "flute", "harp", "oboe"});
constexpr auto adjectives = std::to_array<std::string_view>(
    {"Amber", "Quiet", "Hollow", "Silver", "Late", "Paper", "Distant", "Salt", "Northern", "Slow", "Copper",
     "Second", "Glass", "Open", "Winter", "Borrowed"});
constexpr auto nouns = std::to_array<std::string_view>(
    {"Harbour", "Lantern", "Orchard", "Signal", "Staircase", "Meadow", "Compass", "Letter", "Tide", "Window",
     "Engine", "Garden", "Bridge", "Ferry", "Kite", "Parade", "Mirror", "Quarry"});
constexpr auto beginnings = std::to_array<std::string_view>(
    {"Bel", "Cor", "Dav", "Fen", "Gal", "Hes", "Jor", "Kel", "Lor", "Mir", "Nev", "Or", "Pel", "Tav", "Vel"});
constexpr auto endings =
    std::to_array<std::string_view>({"a", "an", "ek", "en", "ia", "il", "in", "o", "or", "u"});

/// Builds up a table row by row.
class Builder {
  public:
    Builder(std::string name, std::vector<ColumnInfo> columns, std::uint64_t rows)
        : table_(std::make_shared<storage::Table>()) {
        table_->name = std::move(name);
        table_->columns = std::move(columns);
        for (const ColumnInfo& column : table_->columns) {
            columns_.push_back(std::make_shared<Column>(column.type));
            columns_.back()->reserve(static_cast<std::size_t>(rows));
        }
    }

    /// Values in the order of the columns.
    template <class... Values>
    void add(const Values&... values) {
        std::size_t index = 0;
        (columns_[index++]->append_value(values), ...);
    }
    [[nodiscard]] Result<storage::TablePtr> finish(const WorkOptions& work) {
        table_->rows = columns_.front()->size();
        table_->data.assign(columns_.begin(), columns_.end());
        QUARRY_CHECK(storage::collect_statistics(*table_, work));
        return table_;
    }

  private:
    std::shared_ptr<storage::Table> table_;
    std::vector<std::shared_ptr<Column>> columns_;
};

const Type integer{TypeId::integer};
const Type text{TypeId::varchar};

std::int32_t whole(std::uint64_t number) { return static_cast<std::int32_t>(number); }

Result<storage::TablePtr> stations(const WorkOptions& work) {
    Builder table("stations", {{"station_id", integer}, {"name", text}, {"region", text}}, station_count);
    for (std::size_t id = 0; id < station_count; ++id) {
        const std::string name =
            std::string(places[id % places.size()]) + " " + std::string(kinds[id / places.size()]);
        table.add(whole(id + 1), std::string_view(name), regions[id % regions.size()]);
    }
    return table.finish(work);
}

bool is_new(std::uint64_t track) { return track >= track_count - new_track_count; }

Result<storage::TablePtr> tracks(const WorkOptions& work) {
    Random random(1);
    Builder table("tracks",
                  {{"track_id", integer}, {"title", text}, {"genre", text}, {"release_year", integer}},
                  track_count);
    for (std::uint64_t id = 0; id < track_count; ++id) {
        // One after the other: inside of one expression each compiler has its own order.
        std::string title(random.one_of(adjectives));
        title += ' ';
        title += random.one_of(nouns);
        const std::int32_t year = is_new(id) ? last_year : last_year - 1 - whole(random.often_small(60));
        const std::string_view genre = random.one_of(genres);
        table.add(whole(id + 1), std::string_view(title), genre, year);
    }
    return table.finish(work);
}

Result<storage::TablePtr> credits(const WorkOptions& work) {
    Random random(2);
    Builder table("credits", {{"track_id", integer}, {"musician", text}, {"instrument", text}},
                  4 * track_count);
    std::vector<std::string> musicians;
    for (const std::string_view first : beginnings) {
        for (const std::string_view middle : endings) {
            for (const std::string_view last : beginnings)
                musicians.push_back(std::string(first) + std::string(middle) + " " + std::string(last) +
                                    std::string(random.one_of(endings)));
        }
    }
    for (std::uint64_t id = 0; id < track_count; ++id) {
        for (std::uint64_t left = 1 + random.below(7); left > 0; --left) {
            const std::string_view musician =
                musicians[static_cast<std::size_t>(random.often_small(musicians.size()))];
            const auto instrument = static_cast<std::size_t>(random.often_small(instruments.size()));
            table.add(whole(id + 1), musician, instruments[instrument]);
        }
    }
    return table.finish(work);
}

/// Ordered by the day, as a log is.
Result<storage::TablePtr> plays(const WorkOptions& work) {
    static constexpr std::uint64_t days = 335;
    static constexpr std::uint64_t before_check = 8'192;
    Random random(3);
    const std::int32_t first_day = calendar::days_from({last_year, 1, 1});
    Builder table("plays",
                  {{"track_id", integer},
                   {"station_id", integer},
                   {"played_on", Type{TypeId::date}},
                   {"seconds", integer},
                   {"listeners", integer}},
                  play_count);
    for (std::uint64_t play = 0; play < play_count; ++play) {
        if (play % before_check == 0)
            QUARRY_CHECK(work.check());
        const std::uint64_t old_tracks = track_count - new_track_count;
        const std::uint64_t track = random.percent(41) ? old_tracks + random.often_small(new_track_count)
                                                       : random.often_small(old_tracks);
        // Every track has its length, and some are not played to the end.
        const std::uint64_t length = 120 + track * 7'919 % 240;
        const std::uint64_t seconds = random.percent(85) ? length : 20 + random.below(length - 20);
        const std::uint64_t station = random.below(station_count);
        table.add(whole(track + 1), whole(station + 1), first_day + whole(play * days / play_count),
                  whole(seconds), whole((station * station * 31 + 400) * (50 + random.below(100)) / 100));
    }
    return table.finish(work);
}

} // namespace

Result<std::vector<storage::TablePtr>> sample_tables(const WorkOptions& work) {
    return guarded([&]() -> Result<std::vector<storage::TablePtr>> {
        std::vector<storage::TablePtr> tables;
        for (const auto make : {stations, tracks, credits, plays}) {
            QUARRY_TRY(table, make(work));
            tables.push_back(std::move(table));
        }
        return tables;
    });
}

} // namespace quarry

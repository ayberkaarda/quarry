#include "engine/exec/rows.hpp"
#include "engine/storage/spill.hpp"

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace quarry;
using namespace quarry::exec;

namespace {

const Type integer{TypeId::integer};
const Type varchar{TypeId::varchar};
const Type wide = Type::decimal(38, 0);

Vector texts(const std::vector<std::string>& values) {
    const auto arena = std::make_shared<TextArena>();
    Vector result = Vector::create(varchar, values.size());
    for (std::size_t index = 0; index < values.size(); ++index) {
        if (values[index] == "null") {
            result.mutable_validity()[index] = 0;
        } else {
            result.mutable_values<std::string_view>()[index] = arena->add(values[index]);
        }
    }
    result.keep(arena);
    return result;
}

class MemoryFile : public storage::SpillFile {
  protected:
    Result<void> write_at(std::uint64_t offset, std::string_view bytes) override {
        bytes_.resize(std::max(bytes_.size(), static_cast<std::size_t>(offset) + bytes.size()));
        bytes_.replace(static_cast<std::size_t>(offset), bytes.size(), bytes);
        return {};
    }
    Result<void> read_at(std::uint64_t offset, char* into, std::size_t count) const override {
        bytes_.copy(into, count, static_cast<std::size_t>(offset));
        return {};
    }

  private:
    std::string bytes_;
};

} // namespace

TEST_CASE("values of rows lie at places that fit to their types") {
    RowLayout layout(8, {Type{TypeId::boolean}, wide, integer, varchar});
    CHECK(layout.field(0).offset == 8);
    CHECK(layout.field(1).offset == 16);
    CHECK(layout.field(2).offset == 32);
    CHECK(layout.field(3).offset % alignof(std::string_view) == 0);
    CHECK(layout.width() % 8 == 0);
    const std::size_t before = layout.width();
    CHECK(layout.add_room(3) == before);
    CHECK(layout.width() == before + 8);
}

TEST_CASE("rows keep values and nulls, in memory and in a file") {
    const RowLayout layout(8, {varchar, integer});
    MemoryBudget budget(0, 1);
    OperatorMemory memory(budget, "a test");
    std::vector<std::string> words;
    for (unsigned number = 0; number < 700; ++number)
        words.push_back(number % 5 == 0   ? "null"
                        : number % 7 == 0 ? ""
                                          : std::string(number % 90U, 'x') + std::to_string(number));
    const Vector text = texts(words);
    Vector numbers = Vector::create(integer, words.size());
    for (std::size_t row = 0; row < words.size(); ++row)
        numbers.mutable_values<std::int32_t>()[row] = static_cast<std::int32_t>(row);
    // Every second row, in groups, so that there are several blocks.
    std::vector<std::uint32_t> chosen;
    for (std::uint32_t row = 1; row < words.size(); row += 2)
        chosen.push_back(row);
    const auto selection = SelectionVector::of(chosen);
    Rows rows(layout, memory);
    std::vector<std::byte*> places;
    for (std::size_t begin = 0; begin < chosen.size(); begin += 50) {
        REQUIRE(rows.reserve(50, 0));
        for (std::size_t index = 0; index < 50; ++index)
            places.push_back(rows.add());
    }
    REQUIRE(places.size() == chosen.size());
    const auto arena = [&](std::size_t /*index*/) -> TextArena& { return rows.texts(); };
    scatter(layout.field(0), text, selection, places, arena);
    scatter(layout.field(1), numbers, selection, places, arena);
    rows.settle();
    CHECK(budget.used() == rows.bytes());

    const auto check = [&](const Rows& now) {
        std::vector<const std::byte*> all;
        now.for_each([&](const std::byte* row) { all.push_back(row); });
        REQUIRE(all.size() == chosen.size());
        const Vector back = gather(layout.field(0), all);
        const Vector number = gather(layout.field(1), all);
        for (std::size_t index = 0; index < all.size(); ++index) {
            const std::string& word = words[chosen[index]];
            REQUIRE(number.at<std::int32_t>(index) == static_cast<std::int32_t>(chosen[index]));
            REQUIRE(back.is_valid(index) == (word != "null"));
            if (word != "null")
                REQUIRE(back.at<std::string_view>(index) == word);
        }
    };
    check(rows);

    // In parts of a small size.
    MemoryFile file;
    static constexpr std::uint64_t most = 4'000;
    const auto spilled = std::move(rows).write(file, most, CancelToken());
    REQUIRE(spilled);
    CHECK(budget.used() == 0);
    CHECK(spilled->size() > 5);
    Rows together(layout, memory);
    for (const Rows::Spilled& part : *spilled) {
        CHECK((Rows::cost_of(part) <= most || part.count == 1));
        Rows back(layout, memory);
        REQUIRE(back.reserve_for(part));
        REQUIRE(back.read(part));
        CHECK(budget.used() == together.bytes() + back.bytes());
        back.for_each([&](const std::byte* row) { together.add_copy(row); });
        together.settle();
    }
    check(together);
}

TEST_CASE("a missing row gives a null") {
    const RowLayout layout(0, {integer});
    alignas(8) std::byte row[16] = {}; // NOLINT(modernize-avoid-c-arrays)
    set<std::int32_t>(row, layout.field(0).offset, 7);
    set<std::uint8_t>(row, layout.field(0).valid, 1);
    const std::vector<const std::byte*> rows = {nullptr, row};
    const Vector values = gather(layout.field(0), rows);
    CHECK_FALSE(values.is_valid(0));
    CHECK(values.is_valid(1));
    CHECK(values.at<std::int32_t>(1) == 7);
}

TEST_CASE("rows never take more memory than they have asked for") {
    const RowLayout layout(8, {varchar});
    MemoryBudget budget(60'000, 1);
    OperatorMemory memory(budget, "a test");
    std::vector<std::string> words;
    for (unsigned number = 0; number < 5'000; ++number)
        words.push_back(std::string(number % 200U, 'y') + std::to_string(number % 40));
    const Vector text = texts(words);
    Rows rows(layout, memory);
    std::size_t added = 0;
    for (; added < words.size(); ++added) {
        if (!rows.reserve(1, words[added].size()))
            break;
        const std::uint64_t allowed = rows.bytes();
        std::byte* const row = rows.add();
        const std::vector<std::byte*> place = {row};
        scatter(layout.field(0), text, SelectionVector::of({static_cast<std::uint32_t>(added)}), place,
                [&](std::size_t /*index*/) -> TextArena& { return rows.texts(); });
        rows.settle();
        REQUIRE(rows.bytes() <= allowed);
        REQUIRE(budget.used() <= 60'000);
    }
    CHECK(added > 100);
    CHECK(added < words.size());
}

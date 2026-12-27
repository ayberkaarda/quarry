#pragma once

#include "engine/common/cancel.hpp"
#include "engine/exec/rows.hpp"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

/// Writes rows to a file without room for a copy of them.
namespace quarry::exec {

/// What a string_view becomes in a file: the place in all texts together.
struct StoredText {
    std::size_t place;
    std::size_t size;
};
static_assert(sizeof(StoredText) == sizeof(std::string_view));

/// Small pieces are written together, because every write costs as much as thousands of bytes.
class SpillBuffer {
  public:
    /// The most that is in memory. No budget knows of it.
    static constexpr std::size_t largest = std::size_t{64} * 1'024;

    /// Everything is one block of the file.
    SpillBuffer(storage::SpillFile& file, storage::SpillFile::Block& block, const CancelToken& cancel)
        : file_(file), block_(block), cancel_(cancel) {}

    [[nodiscard]] Result<void> write(std::string_view bytes) {
        if (waiting_.size() + bytes.size() > largest)
            QUARRY_CHECK(flush());
        if (bytes.size() < largest) {
            waiting_ += bytes;
            return {};
        }
        return append(bytes);
    }
    [[nodiscard]] Result<void> flush() {
        if (waiting_.empty())
            return {};
        QUARRY_CHECK(append(waiting_));
        waiting_.clear();
        return {};
    }

  private:
    /// If the disk is busy, each write can take many milliseconds.
    [[nodiscard]] Result<void> append(std::string_view bytes) {
        if (cancel_.should_stop())
            return cancelled();
        return file_.append(block_, bytes);
    }

    storage::SpillFile& file_;
    storage::SpillFile::Block& block_;
    const CancelToken& cancel_;
    std::string waiting_;
};

/// Gives the texts of rows places one after the other. The same text gets one place if it comes again
/// from the same memory, as rows with equal long texts do.
class TextPlaces {
  public:
    /// The place, and whether nobody had it before.
    [[nodiscard]] std::pair<std::size_t, bool> place_of(std::string_view text) {
        if (text.data() == last_.data() && text.size() == last_.size())
            return {last_place_, false};
        bool is_new = true;
        std::size_t place = size_;
        if (text.size() >= large) {
            const auto [found, added] = known_.try_emplace(text.data(), text.size(), size_);
            if (!added && found->second.first == text.size()) {
                place = found->second.second;
                is_new = false;
            }
        }
        if (is_new)
            size_ += text.size();
        last_ = text;
        last_place_ = place;
        return {place, is_new};
    }
    /// The bytes of all places.
    [[nodiscard]] std::size_t size() const { return size_; }

  private:
    static constexpr std::size_t large = 1'024;

    std::size_t size_ = 0;
    std::string_view last_;
    std::size_t last_place_ = 0;
    std::unordered_map<const char*, std::pair<std::size_t, std::size_t>> known_; // size and place
};

/// Writes the rows from `cursor` on, at most `most` bytes with their texts, but at least one row.
/// The cursor goes behind the last one. A cursor has `at_end()`, `row()` and `next()`, and a copy of
/// it goes the same way again.
template <class Cursor>
[[nodiscard]] Result<Rows::Spilled> spill_rows(const RowLayout& layout, storage::SpillFile& file,
                                               Cursor& cursor, std::uint64_t most,
                                               const CancelToken& cancel) {
    const Cursor first = cursor;
    Rows::Spilled result;
    result.file = &file;
    const std::size_t width = layout.width();
    TextPlaces places;
    std::vector<std::byte> image(width);
    SpillBuffer rows(file, result.rows, cancel);
    std::size_t text_bytes = 0;
    while (!cursor.at_end()) {
        std::memcpy(image.data(), cursor.row(), width);
        for (const std::uint32_t offset : layout.texts()) {
            const auto text = get<std::string_view>(image.data(), offset);
            if (!text.empty())
                set(image.data(), offset, StoredText{places.place_of(text).first, text.size()});
        }
        if (result.count > 0 && (result.count + 1) * width + places.size() > most)
            break;
        text_bytes = places.size();
        QUARRY_CHECK(rows.write({reinterpret_cast<const char*>(image.data()), width}));
        ++result.count;
        cursor.next();
    }
    QUARRY_CHECK(rows.flush());
    if (text_bytes == 0)
        return result;
    // The same way again, which gives the texts the same places.
    places = {};
    SpillBuffer texts(file, result.texts, cancel);
    Cursor again = first;
    for (std::size_t index = 0; index < result.count; ++index, again.next()) {
        for (const std::uint32_t offset : layout.texts()) {
            const auto text = get<std::string_view>(again.row(), offset);
            if (!text.empty() && places.place_of(text).second)
                QUARRY_CHECK(texts.write(text));
        }
    }
    QUARRY_CHECK(texts.flush());
    return result;
}

} // namespace quarry::exec

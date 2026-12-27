#include "engine/exec/rows.hpp"

#include "engine/exec/kernels.hpp"

#include <algorithm>
#include <bit>
#include <functional>
#include <string>
#include <type_traits>
#include <utility>

namespace quarry::exec {

namespace {

/// Blocks grow up to this size, so that small partitions stay small.
constexpr std::size_t largest_block = std::size_t{256} * 1'024;
constexpr std::size_t first_rows = 4;

/// What a string_view becomes in a file: the place in all texts together.
struct StoredText {
    std::size_t place;
    std::size_t size;
};
static_assert(sizeof(StoredText) == sizeof(std::string_view));

constexpr std::size_t round_up(std::size_t size, std::size_t to) { return (size + to - 1) / to * to; }

} // namespace

// ---- layout

RowLayout::RowLayout(std::size_t header, const std::vector<Type>& types) : width_(round_up(header, 8)) {
    fields_.reserve(types.size());
    for (const Type& type : types) {
        const std::size_t size = dispatch(type.physical(), []<class T>() { return sizeof(T); });
        width_ = round_up(width_, std::min<std::size_t>(size, 8));
        fields_.push_back({type, static_cast<std::uint32_t>(width_), 0});
        if (type.physical() == PhysicalType::text)
            add_text(width_);
        width_ += size;
    }
    for (Field& field : fields_)
        field.valid = static_cast<std::uint32_t>(width_++);
    width_ = round_up(width_, 8);
}

std::size_t RowLayout::add_room(std::size_t size) {
    const std::size_t offset = width_;
    width_ += round_up(size, 8);
    return offset;
}

bool RowLayout::same(const std::byte* a, const std::byte* b, std::size_t fields) const {
    for (std::size_t index = 0; index < fields; ++index) {
        const Field& field = fields_[index];
        const bool valid = get<std::uint8_t>(a, field.valid) != 0;
        if (valid != (get<std::uint8_t>(b, field.valid) != 0))
            return false;
        if (valid && !dispatch(field.type.physical(), [&]<class T>() {
                return equal<T>(get<T>(a, field.offset), get<T>(b, field.offset));
            }))
            return false;
    }
    return true;
}

std::weak_ordering RowLayout::order(const std::byte* a, const std::byte* b, std::size_t fields) const {
    for (std::size_t index = 0; index < fields; ++index) {
        const Field& field = fields_[index];
        const auto valid = get<std::uint8_t>(a, field.valid);
        if (const auto order = valid <=> get<std::uint8_t>(b, field.valid); order != 0)
            return order;
        if (valid == 0)
            continue;
        const std::weak_ordering order = dispatch(field.type.physical(), [&]<class T>() {
            return quarry::order<T>(get<T>(a, field.offset), get<T>(b, field.offset));
        });
        if (order != 0)
            return order;
    }
    return std::weak_ordering::equivalent;
}

std::size_t RowLayout::text_bytes(const std::byte* row) const {
    std::size_t bytes = 0;
    for (const std::uint32_t offset : texts_)
        bytes += get<std::string_view>(row, offset).size();
    return bytes;
}

// ---- table

std::uint64_t RowDirectory::cost_of(std::size_t rows) {
    return std::uint64_t{std::bit_ceil(std::max<std::size_t>(rows * 2, 16))} * sizeof(std::uint64_t);
}

RowDirectory& RowDirectory::operator=(RowDirectory&& other) noexcept {
    if (this == &other)
        return *this;
    claim_.free(std::move(entries_));
    entries_ = std::move(other.entries_);
    mask_ = other.mask_;
    count_ = other.count_;
    claim_ = std::move(other.claim_);
    return *this;
}

bool RowDirectory::reset(std::size_t rows) {
    claim_.free(std::move(entries_));
    entries_ = {};
    count_ = 0;
    if (!claim_.grow(cost_of(rows)))
        return false;
    entries_.resize(std::bit_ceil(std::max<std::size_t>(rows * 2, 16)));
    mask_ = entries_.size() - 1;
    return true;
}

bool RowDirectory::grow(std::size_t rows) {
    const std::uint64_t before = claim_.bytes();
    if (!claim_.grow(cost_of(rows)))
        return false;
    std::vector<std::uint64_t> old(std::bit_ceil(std::max<std::size_t>(rows * 2, 16)));
    old.swap(entries_);
    mask_ = entries_.size() - 1;
    for (const std::uint64_t entry : old) {
        if (entry == 0)
            continue;
        auto slot = static_cast<std::size_t>(get<std::uint64_t>(pointer(entry), hash_offset)) & mask_;
        while (entries_[slot] != 0)
            slot = (slot + 1) & mask_;
        entries_[slot] = entry;
    }
    old = {};
    claim_.shrink(before);
    return true;
}

void RowDirectory::clear() {
    std::ranges::fill(entries_, 0);
    count_ = 0;
}

// ---- rows

Rows& Rows::operator=(Rows&& other) noexcept {
    if (this == &other)
        return *this;
    free();
    layout_ = other.layout_;
    claim_ = std::move(other.claim_);
    blocks_ = std::move(other.blocks_);
    open_ = other.open_;
    room_ = other.room_;
    count_ = other.count_;
    block_bytes_ = other.block_bytes_;
    texts_ = std::move(other.texts_);
    return *this;
}

std::size_t Rows::next_capacity(std::size_t rows) const {
    const std::size_t largest = std::max<std::size_t>(largest_block / layout_->width(), 1);
    const std::size_t usual = blocks_.empty() ? first_rows : std::min(blocks_.back().capacity * 2, largest);
    return std::max(rows, usual);
}

void Rows::add_block(std::size_t rows) {
    const std::size_t words = rows * layout_->width() / 8;
    blocks_.push_back(
        {std::make_unique<std::uint64_t[]>(words), 0, rows}); // NOLINT(modernize-avoid-c-arrays)
    room_ += rows;
    block_bytes_ += words * 8;
}

bool Rows::reserve(std::size_t rows, std::size_t text_bytes) {
    settle();
    const std::size_t block = rows > room_ ? next_capacity(rows - room_) : 0;
    const std::uint64_t cost =
        std::uint64_t{block} * layout_->width() + (text_bytes == 0 ? 0 : texts_.cost_of(text_bytes));
    if (!claim_.grow(cost))
        return false;
    if (block > 0)
        add_block(block);
    if (text_bytes > 0)
        texts_.prepare(text_bytes);
    return true;
}

void Rows::settle() {
    const std::uint64_t bytes = block_bytes_ + texts_.memory();
    if (bytes <= claim_.bytes()) {
        claim_.shrink(claim_.bytes() - bytes);
    } else {
        static_cast<void>(claim_.grow(bytes - claim_.bytes()));
    }
}

std::byte* Rows::add() {
    if (room_ == 0)
        static_cast<void>(reserve(1, 0)); // without a limit nobody has to ask for room
    while (blocks_[open_].count == blocks_[open_].capacity)
        ++open_;
    Block& block = blocks_[open_];
    ++count_;
    --room_;
    return block.bytes() + layout_->width() * block.count++;
}

std::byte* Rows::add_copy(const std::byte* row) {
    std::byte* const copy = add();
    std::memcpy(copy, row, layout_->width());
    for (const std::uint32_t offset : layout_->texts())
        set(copy, offset, texts_.add(get<std::string_view>(copy, offset)));
    return copy;
}

std::uint64_t Rows::Spilled::row_bytes() const {
    std::uint64_t bytes = 0;
    for (const storage::SpillFile::Block& block : rows)
        bytes += block.size;
    return bytes;
}

Result<Rows::Spilled> Rows::write(storage::SpillFile& file) && {
    Spilled result;
    result.file = &file;
    result.count = count_;
    const std::vector<TextArena::Block>& texts = texts_.blocks();
    std::vector<std::uint64_t> begins;
    begins.reserve(texts.size());
    for (const TextArena::Block& block : texts) {
        begins.push_back(result.text_bytes);
        result.text_bytes += block.used;
    }
    if (!layout_->texts().empty()) {
        // A pointer becomes the place in all blocks together. Texts mostly lie in the order of the rows.
        std::size_t last = 0;
        const auto is_in = [&](const char* text, std::size_t block) {
            const char* const begin = texts[block].bytes.get();
            return !std::less<>()(text, begin) && std::less<>()(text, begin + texts[block].used);
        };
        for_each([&](std::byte* row) {
            for (const std::uint32_t offset : layout_->texts()) {
                const auto text = get<std::string_view>(row, offset);
                if (text.empty())
                    continue;
                for (std::size_t step = 0; step < texts.size() && !is_in(text.data(), last); ++step)
                    last = last + 1 == texts.size() ? 0 : last + 1;
                const auto within = static_cast<std::size_t>(text.data() - texts[last].bytes.get());
                set(row, offset, StoredText{static_cast<std::size_t>(begins[last]) + within, text.size()});
            }
        });
    }
    // Small blocks are written together, because every write costs as much as thousands of bytes.
    std::string waiting;
    const auto write_waiting = [&](std::vector<storage::SpillFile::Block>& places) -> Result<void> {
        if (waiting.empty())
            return {};
        QUARRY_TRY_CONST(place, file.write(waiting));
        places.push_back(place);
        waiting.clear();
        return {};
    };
    const auto write = [&](std::string_view bytes,
                           std::vector<storage::SpillFile::Block>& places) -> Result<void> {
        static constexpr std::size_t enough = std::size_t{64} * 1'024;
        if (waiting.size() + bytes.size() > enough)
            QUARRY_CHECK(write_waiting(places));
        if (bytes.size() < enough) {
            waiting += bytes;
            return {};
        }
        QUARRY_TRY_CONST(place, file.write(bytes));
        places.push_back(place);
        return {};
    };
    for (Block& block : blocks_) {
        QUARRY_CHECK(write({reinterpret_cast<const char*>(block.bytes()), block.count * layout_->width()},
                           result.rows));
        block.memory.reset();
    }
    QUARRY_CHECK(write_waiting(result.rows));
    for (const TextArena::Block& block : texts)
        QUARRY_CHECK(write({block.bytes.get(), block.used}, result.texts));
    QUARRY_CHECK(write_waiting(result.texts));
    blocks_.clear();
    texts_ = TextArena();
    claim_.clear();
    return result;
}

std::uint64_t Rows::cost_of(const Spilled& spilled) {
    return spilled.row_bytes() +
           std::max<std::uint64_t>(spilled.text_bytes, spilled.text_bytes == 0 ? 0 : 256);
}

bool Rows::reserve_for(const Spilled& spilled) { return claim_.grow(cost_of(spilled)); }

Result<void> Rows::read(const Spilled& spilled) {
    const std::size_t width = layout_->width();
    add_block(spilled.count);
    Block& block = blocks_.back();
    std::size_t at = 0;
    for (const storage::SpillFile::Block& place : spilled.rows) {
        QUARRY_CHECK(spilled.file->read(place, reinterpret_cast<char*>(block.bytes()) + at));
        at += static_cast<std::size_t>(place.size);
    }
    block.count = spilled.count;
    count_ = spilled.count;
    room_ = 0;
    if (spilled.text_bytes == 0)
        return {};
    char* const texts = texts_.allocate(static_cast<std::size_t>(spilled.text_bytes));
    at = 0;
    for (const storage::SpillFile::Block& place : spilled.texts) {
        QUARRY_CHECK(spilled.file->read(place, texts + at));
        at += static_cast<std::size_t>(place.size);
    }
    std::byte* row = block.bytes();
    for (std::size_t index = 0; index < count_; ++index, row += width) {
        for (const std::uint32_t offset : layout_->texts()) {
            const auto text = get<StoredText>(row, offset);
            if (text.size > 0)
                set(row, offset, std::string_view(texts + text.place, text.size));
        }
    }
    return {};
}

// ---- values

Vector gather(const RowLayout::Field& field, std::span<const std::byte* const> rows) {
    Vector result = Vector::create(field.type, rows.size());
    bool any_null = false;
    dispatch(field.type.physical(), [&]<class T>() {
        T* const values = result.mutable_values<T>();
        for (std::size_t index = 0; index < rows.size(); ++index) {
            if (rows[index] != nullptr && get<std::uint8_t>(rows[index], field.valid) != 0) {
                values[index] = get<T>(rows[index], field.offset);
            } else {
                any_null = true;
            }
        }
    });
    if (any_null) {
        std::uint8_t* const validity = result.mutable_validity();
        for (std::size_t index = 0; index < rows.size(); ++index)
            validity[index] = rows[index] == nullptr ? 0 : get<std::uint8_t>(rows[index], field.valid);
    }
    return result;
}

void add_text_sizes(const Vector& vector, const SelectionVector& selection, std::span<std::size_t> sizes) {
    if (vector.type().physical() != PhysicalType::text)
        return;
    for (std::size_t index = 0; index < sizes.size(); ++index) {
        const std::size_t row = selection[index];
        if (vector.is_valid(row))
            sizes[index] += vector.at<std::string_view>(row).size();
    }
}

std::vector<std::uint64_t> hash_rows(const std::vector<Vector>& keys, const SelectionVector& selection) {
    std::vector<std::uint64_t> hashes(selection.count(), 0);
    for (const Vector& key : keys) {
        dispatch(key.type().physical(), [&]<class T>() {
            const Reader<T> values(key);
            const bool any_null = key.has_validity();
            for (std::size_t index = 0; index < hashes.size(); ++index) {
                const std::size_t row = selection[index];
                static constexpr std::uint64_t null = 0x9ae1'6a3b'2f90'404fU;
                hashes[index] = mix(hashes[index], !any_null || key.is_valid(row) ? hash(values[row]) : null);
            }
        });
    }
    return hashes;
}

void keep_same(const RowLayout::Field& field, const Vector& vector, const SelectionVector& selection,
               std::span<const std::byte* const> rows, std::vector<std::uint32_t>& pairs,
               std::vector<std::uint32_t>& others) {
    const bool any_null = vector.has_validity();
    dispatch(field.type.physical(), [&]<class T>() {
        const Reader<T> values(vector);
        std::size_t kept = 0;
        for (const std::uint32_t index : pairs) {
            const std::size_t row = selection[index];
            const std::byte* const stored = rows[index];
            const bool valid = get<std::uint8_t>(stored, field.valid) != 0;
            const bool same = !any_null || vector.is_valid(row)
                                  ? valid && equal<T>(values[row], get<T>(stored, field.offset))
                                  : !valid;
            if (same) {
                pairs[kept++] = index;
            } else {
                others.push_back(index);
            }
        }
        pairs.resize(kept);
    });
}

} // namespace quarry::exec

#pragma once

#include "engine/common/values.hpp"
#include "engine/common/vector.hpp"
#include "engine/exec/memory.hpp"
#include "engine/storage/spill.hpp"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#ifdef _MSC_VER
#include <xmmintrin.h>
#endif

/// Rows that joins, aggregates and sorts keep. All values of a row lie next to each other,
/// so whoever finds one of them has the others too, and a row can be moved as bytes.
namespace quarry::exec {

/// Reads and writes a value inside of a row.
template <class T>
[[nodiscard]] T get(const std::byte* row, std::size_t offset) {
    T value;
    std::memcpy(static_cast<void*>(&value), row + offset, sizeof(T));
    return value;
}
template <class T>
void set(std::byte* row, std::size_t offset, const T& value) {
    std::memcpy(row + offset, static_cast<const void*>(&value), sizeof(T));
}

/// Tells the processor that this memory is needed soon.
inline void prefetch(const void* place) {
#ifdef _MSC_VER
    _mm_prefetch(static_cast<const char*>(place), _MM_HINT_T0);
#else
    __builtin_prefetch(place);
#endif
}

/// Where things are in a row: a header, whose meaning only its user knows, the values, one
/// byte for each value that says whether it is not null, and room at the end, for example for
/// sums. A text is a string_view of bytes that belong to the same `Rows`.
class RowLayout {
  public:
    struct Field {
        Type type;
        std::uint32_t offset = 0;
        std::uint32_t valid = 0;
    };

    RowLayout(std::size_t header, const std::vector<Type>& types);

    [[nodiscard]] const std::vector<Field>& fields() const { return fields_; }
    [[nodiscard]] const Field& field(std::size_t index) const { return fields_[index]; }
    [[nodiscard]] std::size_t width() const { return width_; }
    /// Adds room at the end, and gives its offset. All rows begin at a multiple of 8.
    std::size_t add_room(std::size_t size);
    /// Says that there is a string_view in the room at the end.
    void add_text(std::size_t offset) { texts_.push_back(static_cast<std::uint32_t>(offset)); }
    /// Where all string_views are.
    [[nodiscard]] const std::vector<std::uint32_t>& texts() const { return texts_; }

    /// Whether two rows have the same values in the first fields. Nulls are equal to each other.
    [[nodiscard]] bool same(const std::byte* a, const std::byte* b, std::size_t fields) const;
    /// An order of all rows with other values in the first fields. Nulls come first.
    [[nodiscard]] std::weak_ordering order(const std::byte* a, const std::byte* b, std::size_t fields) const;
    /// The bytes of all texts in a row.
    [[nodiscard]] std::size_t text_bytes(const std::byte* row) const;

  private:
    std::vector<Field> fields_;
    std::vector<std::uint32_t> texts_;
    std::size_t width_;
};

/// Rows of one layout that one thread adds. They never move, so others can point to them.
class Rows {
  public:
    Rows(const RowLayout& layout, OperatorMemory& memory) : layout_(&layout), claim_(memory) {}
    ~Rows() { free(); }
    Rows(Rows&& other) noexcept = default;
    Rows& operator=(Rows&& other) noexcept;
    Rows(const Rows&) = delete;
    Rows& operator=(const Rows&) = delete;

    /// Makes room for this many more rows with this many bytes of texts. False if the
    /// limit for the memory does not allow it. Then nothing has changed.
    [[nodiscard]] bool reserve(std::size_t rows, std::size_t text_bytes);
    /// One more row, all of it zero. With a limit there has to be room.
    [[nodiscard]] std::byte* add();
    /// One more row with the same content, texts included.
    std::byte* add_copy(const std::byte* row);
    /// For the texts of these rows.
    [[nodiscard]] TextArena& texts() { return texts_; }
    /// Counts memory for texts that were added without room, which only happens without a limit.
    void settle();

    [[nodiscard]] std::size_t count() const { return count_; }
    /// The memory that it holds.
    [[nodiscard]] std::uint64_t bytes() const { return claim_.bytes(); }

    template <class Function>
    void for_each(Function&& function) const {
        const std::size_t width = layout_->width();
        for (const Block& block : blocks_) {
            std::byte* row = block.bytes();
            for (std::size_t index = 0; index < block.count; ++index, row += width)
                function(row);
        }
    }

    /// Moves everything to a file. The memory is free afterwards.
    /// It says where they are. There can be very many of these, and no budget knows of them.
    struct Spilled {
        storage::SpillFile* file = nullptr;
        std::size_t count = 0;
        storage::SpillFile::Block rows;
        storage::SpillFile::Block texts;
    };
    /// Each part has about `most` bytes, or one row if that is larger. So reading one needs little memory.
    [[nodiscard]] Result<std::vector<Spilled>> write(storage::SpillFile& file, std::uint64_t most,
                                                     const CancelToken& cancel) &&;
    /// What `read` will take.
    [[nodiscard]] static std::uint64_t cost_of(const Spilled& spilled);
    /// Reads them again. There has to be room in this one, which is empty: see `reserve_for`.
    [[nodiscard]] bool reserve_for(const Spilled& spilled);
    [[nodiscard]] Result<void> read(const Spilled& spilled);

  private:
    struct Block {
        std::unique_ptr<std::uint64_t[]> memory; // NOLINT(modernize-avoid-c-arrays)
        std::size_t count = 0;
        std::size_t capacity = 0;

        [[nodiscard]] std::byte* bytes() const { return reinterpret_cast<std::byte*>(memory.get()); }
    };

    struct Cursor;

    [[nodiscard]] std::size_t next_capacity(std::size_t rows) const;
    void add_block(std::size_t rows);
    void free() noexcept { claim_.free(std::pair(std::move(blocks_), std::move(texts_))); }

    const RowLayout* layout_;
    MemoryClaim claim_;
    std::vector<Block> blocks_;
    std::size_t open_ = 0; // the first block that is not full
    std::size_t room_ = 0; // rows
    std::size_t count_ = 0;
    std::uint64_t block_bytes_ = 0;
    TextArena texts_;
};

/// Writes the values of a vector into rows, one for each selected row. `texts(index)` is the
/// memory for the texts of the row with this index.
template <class Texts>
void scatter(const RowLayout::Field& field, const Vector& vector, const SelectionVector& selection,
             std::span<std::byte* const> rows, Texts&& texts) {
    const bool any_null = vector.has_validity();
    dispatch(field.type.physical(), [&]<class T>() {
        const T* const values = vector.values<T>();
        for (std::size_t index = 0; index < rows.size(); ++index) {
            const std::size_t from = vector.index(selection[index]);
            if (any_null && vector.validity()[from] == 0)
                continue; // the row is zero already
            set<std::uint8_t>(rows[index], field.valid, 1);
            if constexpr (std::is_same_v<T, std::string_view>) {
                set<T>(rows[index], field.offset, texts(index).add(values[from]));
            } else {
                set<T>(rows[index], field.offset, values[from]);
            }
        }
    });
}

/// Rows that are found by a hash begin with it.
inline constexpr std::size_t hash_offset = 0;

/// Finds rows by their hashes: a table of pointers. The upper 16 bits of an entry are a part of
/// the hash, so that rows with another one are seldom looked at.
class RowDirectory {
  public:
    explicit RowDirectory(OperatorMemory& memory) : claim_(memory) {}
    ~RowDirectory() { claim_.free(std::move(entries_)); }
    RowDirectory(RowDirectory&& other) noexcept = default;
    RowDirectory& operator=(RowDirectory&& other) noexcept;
    RowDirectory(const RowDirectory&) = delete;
    RowDirectory& operator=(const RowDirectory&) = delete;

    /// Makes an empty table for so many rows. False if the limit for the memory does not allow it.
    [[nodiscard]] bool reset(std::size_t rows);
    /// The same, but the rows stay in it. If it is false, nothing has changed.
    [[nodiscard]] bool grow(std::size_t rows);
    /// What a table for so many rows needs.
    [[nodiscard]] static std::uint64_t cost_of(std::size_t rows);
    /// Rows that still have room.
    [[nodiscard]] std::size_t room() const { return entries_.size() / 2 - count_; }
    [[nodiscard]] std::size_t count() const { return count_; }
    /// Removes all rows, but not the memory.
    void clear();

    /// Walks from entry to entry until it finds one that could have this hash, or a free one.
    /// `slot` is where it begins, and where it was. Null if it was free.
    [[nodiscard]] std::byte* walk(std::uint64_t hash, std::size_t& slot) const {
        const std::uint64_t tag = tag_of(hash);
        while (true) {
            slot &= mask_;
            const std::uint64_t entry = entries_[slot];
            if (entry == 0)
                return nullptr;
            if (entry >> pointer_bits == tag)
                return pointer(entry);
            ++slot;
        }
    }
    /// The entry where `walk` will begin.
    void prefetch_slot(std::uint64_t hash) const {
        prefetch(entries_.data() + (static_cast<std::size_t>(hash) & mask_));
    }
    /// The row in this entry, which is most often the one that `walk` finds.
    void prefetch_row(std::uint64_t hash) const {
        const std::uint64_t entry = entries_[static_cast<std::size_t>(hash) & mask_];
        if (entry != 0)
            prefetch(pointer(entry));
    }
    /// Whether it is so large that most of it is not in a cache near the processor.
    [[nodiscard]] bool is_large() const { return entries_.size() > 32'768; }
    /// Puts a row into the free place that `walk` has found.
    void put(std::size_t slot, std::uint64_t hash, std::byte* row) {
        entries_[slot] = (tag_of(hash) << pointer_bits) |
                         static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(row));
        ++count_;
    }
    template <class Function>
    void for_each(Function&& function) const {
        for (const std::uint64_t entry : entries_) {
            if (entry != 0)
                function(pointer(entry));
        }
    }
    /// Another row with the same hash in the place of the one that `walk` has found.
    void replace(std::size_t slot, std::uint64_t hash, std::byte* row) {
        put(slot, hash, row);
        --count_;
    }

  private:
    // Addresses of programs have 47 bits, or 32 in the browser.
    static constexpr unsigned pointer_bits = 48;
    /// Not the bits that choose the slot, and mostly not those that have chosen the partition.
    [[nodiscard]] static std::uint64_t tag_of(std::uint64_t hash) { return (hash >> 32U) & 0xffffU; }
    [[nodiscard]] static std::byte* pointer(std::uint64_t entry) {
        const std::uint64_t address = entry & ((std::uint64_t{1} << pointer_bits) - 1);
        return reinterpret_cast<std::byte*>( // NOLINT(performance-no-int-to-ptr)
            static_cast<std::uintptr_t>(address));
    }

    std::vector<std::uint64_t> entries_; // the size is a power of two
    std::size_t mask_ = 0;
    std::size_t count_ = 0;
    MemoryClaim claim_;
};

/// The values of rows as a vector. A row can be missing: that gives a null. The texts stay
/// where they are.
[[nodiscard]] Vector gather(const RowLayout::Field& field, std::span<const std::byte* const> rows);

/// Adds the bytes of the texts in the selected rows to `sizes`, one number for each of them.
void add_text_sizes(const Vector& vector, const SelectionVector& selection, std::span<std::size_t> sizes);

/// A hash for each selected row.
[[nodiscard]] std::vector<std::uint64_t> hash_rows(const std::vector<Vector>& keys,
                                                   const SelectionVector& selection);

/// Looks at pairs of a selected row and a stored one. `pairs` are positions in the selection
/// and in `rows`. The ones with other values are moved to `others`.
void keep_same(const RowLayout::Field& field, const Vector& vector, const SelectionVector& selection,
               std::span<const std::byte* const> rows, std::vector<std::uint32_t>& pairs,
               std::vector<std::uint32_t>& others);

} // namespace quarry::exec

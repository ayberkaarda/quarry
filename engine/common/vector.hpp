#pragma once

#include "engine/common/types.hpp"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace quarry {

/// The usual number of rows in a chunk. Tests use smaller ones.
inline constexpr std::size_t default_vector_size = 2'048;

/// The rows of a chunk that are still alive: all, or a list in ascending order.
class SelectionVector {
  public:
    static SelectionVector all(std::size_t count) { return {count, nullptr}; }
    static SelectionVector of(std::vector<std::uint32_t> rows) {
        const std::size_t count = rows.size();
        return {count, std::make_shared<const std::vector<std::uint32_t>>(std::move(rows))};
    }

    [[nodiscard]] std::size_t count() const { return count_; }
    [[nodiscard]] bool empty() const { return count_ == 0; }
    [[nodiscard]] bool is_all() const { return rows_ == nullptr; }
    [[nodiscard]] std::size_t operator[](std::size_t index) const { return rows_ ? (*rows_)[index] : index; }

    template <class Function>
    void for_each(Function&& function) const {
        if (rows_) {
            for (const std::uint32_t row : *rows_)
                function(std::size_t{row});
        } else {
            for (std::size_t row = 0; row < count_; ++row)
                function(row);
        }
    }
    /// The rows for which `keep` is true.
    template <class Predicate>
    [[nodiscard]] SelectionVector where(Predicate&& keep) const {
        std::vector<std::uint32_t> rows(count_);
        std::size_t kept = 0;
        for_each([&](std::size_t row) {
            rows[kept] = static_cast<std::uint32_t>(row);
            kept += keep(row) ? 1 : 0;
        });
        if (kept == count_)
            return *this;
        rows.resize(kept);
        return of(std::move(rows));
    }

    /// `count` of these rows, beginning with number `begin`.
    [[nodiscard]] SelectionVector part(std::size_t begin, std::size_t count) const {
        if (begin == 0 && count == count_)
            return *this;
        std::vector<std::uint32_t> rows(count);
        for (std::size_t index = 0; index < count; ++index) {
            rows[index] = static_cast<std::uint32_t>((*this)[begin + index]);
        }
        return of(std::move(rows));
    }

  private:
    SelectionVector(std::size_t count, std::shared_ptr<const std::vector<std::uint32_t>> rows)
        : count_(count), rows_(std::move(rows)) {}

    std::size_t count_;
    std::shared_ptr<const std::vector<std::uint32_t>> rows_;
};

/// Values of one type, one for each row of a chunk, or one for all rows. A
/// vector shares its memory with other vectors and never changes after it was
/// filled. Rows that were not selected hold a zero value.
class Vector {
  public:
    using Owner = std::shared_ptr<const void>;

    Vector() = default;

    /// Memory for new values, all of them zero and none of them null.
    static Vector create(Type type, std::size_t size);
    /// One value for every row.
    static Vector null(Type type);
    static Vector text(std::string_view value);
    template <class T>
    static Vector constant(Type type, T value) {
        Vector result = create(type, 1);
        result.constant_ = true;
        result.mutable_values<T>()[0] = value;
        return result;
    }
    /// Memory that somebody else owns. No validity means that there are no nulls.
    static Vector view(Type type, const void* values, const std::uint8_t* validity, Owner owner);

    [[nodiscard]] const Type& type() const { return type_; }
    [[nodiscard]] bool is_constant() const { return constant_; }
    void set_constant() { constant_ = true; }
    [[nodiscard]] bool has_validity() const { return validity_ != nullptr; }
    [[nodiscard]] const std::uint8_t* validity() const { return validity_; }
    [[nodiscard]] std::size_t index(std::size_t row) const { return constant_ ? 0 : row; }
    [[nodiscard]] bool is_valid(std::size_t row) const {
        return validity_ == nullptr || validity_[index(row)] != 0;
    }

    template <class T>
    [[nodiscard]] const T* values() const {
        return static_cast<const T*>(values_);
    }
    template <class T>
    [[nodiscard]] const T& at(std::size_t row) const {
        return values<T>()[index(row)];
    }

    /// Only for the code that has just created the vector.
    template <class T>
    [[nodiscard]] T* mutable_values() {
        return static_cast<T*>(const_cast<void*>(values_)); // NOLINT(cppcoreguidelines-pro-type-const-cast)
    }
    /// Has one byte for each value, which is 1 unless it is null.
    [[nodiscard]] std::uint8_t* mutable_validity();
    /// Keeps the memory alive that texts of this vector point to.
    void keep(Owner owner) { owners_.push_back(std::move(owner)); }
    void keep_texts_of(const Vector& other);
    /// Texts get memory of their own. Not for a vector that is a view.
    void copy_texts();
    /// The same values under another type with the same physical type.
    [[nodiscard]] Vector as(Type type) const;
    /// The same values with nulls, one byte for each value. Not for a constant.
    [[nodiscard]] Vector with_validity(const std::uint8_t* validity, Owner owner) const;
    /// The values from `begin` on, without copying them.
    [[nodiscard]] Vector from(std::size_t begin) const;
    /// The rows in the given order. Texts stay where they are.
    [[nodiscard]] Vector gather(std::span<const std::uint32_t> rows) const;

  private:
    Type type_;
    bool constant_ = false;
    std::size_t size_ = 0;
    const void* values_ = nullptr;
    const std::uint8_t* validity_ = nullptr;
    std::vector<Owner> owners_;
};

/// Memory for texts. A text never moves.
class TextArena {
  public:
    /// The text in this memory. A text that equals the one before, or a long one that
    /// was added at any time, is not copied again. So a few long texts in many rows
    /// need as little memory as in the file they come from.
    [[nodiscard]] std::string_view add(std::string_view text);
    /// Room for a text of this size, to be filled by the caller.
    [[nodiscard]] char* allocate(std::size_t size);
    /// The bytes of the texts, without room that is not used.
    [[nodiscard]] std::size_t bytes() const { return bytes_; }

    /// All memory that it has taken from the system.
    [[nodiscard]] std::size_t memory() const { return memory_ + known_.size() * sizeof(Known); }
    /// How much more it needs at most for texts with this many bytes together. After `prepare`
    /// for them they need nothing else.
    [[nodiscard]] std::size_t cost_of(std::size_t size) const;
    void prepare(std::size_t size);

    /// The texts lie in blocks one after the other.
    struct Block {
        std::unique_ptr<char[]> bytes; // NOLINT(modernize-avoid-c-arrays)
        std::size_t used = 0;
        std::size_t capacity = 0;
    };
    [[nodiscard]] const std::vector<Block>& blocks() const { return blocks_; }

  private:
    /// Shorter texts are not looked up. A copy needs little more than its string_view.
    static constexpr std::size_t long_text = 64;

    struct Known {
        std::uint64_t hash = 0;
        std::string_view text; // empty if there is none
    };
    [[nodiscard]] std::string_view copy(std::string_view text);
    [[nodiscard]] std::string_view add_long(std::string_view text);
    void grow_known();
    void add_block(std::size_t size);
    [[nodiscard]] std::size_t next_block(std::size_t size) const;
    [[nodiscard]] std::size_t room() const {
        return blocks_.empty() ? 0 : blocks_.back().capacity - blocks_.back().used;
    }
    /// The slots that the table has with this many texts more.
    [[nodiscard]] std::size_t known_slots(std::size_t more) const;

    std::vector<Block> blocks_;
    std::string_view last_;
    std::vector<Known> known_; // a hash table of the long texts
    std::size_t known_count_ = 0;
    std::size_t bytes_ = 0;
    std::size_t memory_ = 0; // of the blocks
};

/// Vectors of the same length and the rows that are alive.
struct DataChunk {
    std::vector<Vector> columns;
    std::size_t size = 0; // rows including the ones that are not alive
    SelectionVector selection = SelectionVector::all(0);
};

} // namespace quarry

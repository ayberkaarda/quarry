#pragma once

#include "engine/common/values.hpp"
#include "engine/common/vector.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <variant>
#include <vector>

namespace quarry {

/// In a list of rows: none, which gives a null.
inline constexpr std::uint32_t no_row = UINT32_MAX;

/// A column that grows. It owns its texts.
class Column {
  public:
    explicit Column(Type type);

    [[nodiscard]] const Type& type() const { return type_; }
    [[nodiscard]] std::size_t size() const { return size_; }
    [[nodiscard]] bool is_valid(std::size_t row) const { return validity_.empty() || validity_[row] != 0; }
    template <class T>
    [[nodiscard]] const std::vector<T>& values() const {
        return *std::get_if<std::vector<T>>(&values_);
    }

    void append(const Vector& vector, const SelectionVector& selection);
    void append_null();
    /// Adds all rows of another column of the same type, which is empty afterwards. The texts
    /// stay where they are.
    void append(Column&& other);
    void reserve(std::size_t rows);
    /// Copies the bytes of a text.
    template <class T>
    void append_value(T value) {
        if constexpr (std::is_same_v<T, std::string_view>)
            value = texts_->add(value);
        std::get_if<std::vector<T>>(&values_)->push_back(value);
        if (!validity_.empty())
            validity_.push_back(1);
        ++size_;
    }

    /// Nulls are equal to each other here, as in GROUP BY.
    [[nodiscard]] bool same(std::size_t row, const Vector& vector, std::size_t vector_row) const;
    /// Compares two rows that are not null.
    [[nodiscard]] std::weak_ordering order_of(std::size_t a, std::size_t b) const;

    /// Rows [begin, begin + count) without copying them.
    static Vector slice(const std::shared_ptr<const Column>& column, std::size_t begin, std::size_t count);
    /// The rows in the given order. Texts stay where they are.
    [[nodiscard]] static Vector gather(const std::shared_ptr<const Column>& column,
                                       std::span<const std::uint32_t> rows);
    /// The same for a list that can have `no_row` in it.
    [[nodiscard]] static Vector gather_or_null(const std::shared_ptr<const Column>& column,
                                               std::span<const std::uint32_t> rows);

  private:
    using Values =
        std::variant<std::vector<std::uint8_t>, std::vector<std::int32_t>, std::vector<std::int64_t>,
                     std::vector<Int128>, std::vector<double>, std::vector<std::string_view>>;

    Type type_;
    std::size_t size_ = 0;
    Values values_;
    std::vector<std::uint8_t> validity_; // empty while there is no null
    std::shared_ptr<TextArena> texts_ = std::make_shared<TextArena>();
    std::vector<std::shared_ptr<TextArena>> other_texts_; // from other columns
};

/// Rows that a step keeps. Columns and the number of rows only grow together, so
/// the number holds for every column. There can be rows without any column.
class RowStore {
  public:
    explicit RowStore(const std::vector<Type>& types);

    /// Adds the selected rows. The chunk has one vector for each type.
    void append(const DataChunk& chunk);

    [[nodiscard]] std::size_t rows() const { return rows_; }
    [[nodiscard]] const std::vector<std::shared_ptr<const Column>>& columns() const { return shared_; }

  private:
    std::vector<std::shared_ptr<Column>> columns_;
    std::vector<std::shared_ptr<const Column>> shared_; // the same, for readers
    std::size_t rows_ = 0;
};

} // namespace quarry

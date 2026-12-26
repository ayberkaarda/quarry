#include "engine/common/column.hpp"

#include <algorithm>
#include <iterator>
#include <type_traits>
#include <utility>

namespace quarry {

Column::Column(Type type) : type_(type) {
    dispatch(type.physical(), [&]<class T>() { values_ = std::vector<T>(); });
}

void Column::append(const Vector& vector, const SelectionVector& selection) {
    dispatch(type_.physical(), [&]<class T>() {
        auto& values = *std::get_if<std::vector<T>>(&values_);
        const T* const from = vector.values<T>();
        selection.for_each([&](std::size_t row) {
            const T& value = from[vector.index(row)];
            if constexpr (std::is_same_v<T, std::string_view>) {
                values.push_back(texts_->add(value));
            } else {
                values.push_back(value);
            }
        });
    });
    if (vector.has_validity()) {
        if (validity_.empty())
            validity_.resize(size_, 1);
        selection.for_each([&](std::size_t row) { validity_.push_back(vector.is_valid(row) ? 1 : 0); });
    } else if (!validity_.empty()) {
        validity_.resize(size_ + selection.count(), 1);
    }
    size_ += selection.count();
}

void Column::append(Column&& other) {
    if (!other.validity_.empty() || !validity_.empty()) {
        validity_.resize(size_, 1);
        if (other.validity_.empty())
            validity_.resize(size_ + other.size_, 1);
        else
            validity_.insert(validity_.end(), other.validity_.begin(), other.validity_.end());
    }
    dispatch(type_.physical(), [&]<class T>() {
        auto& to = *std::get_if<std::vector<T>>(&values_);
        auto& from = *std::get_if<std::vector<T>>(&other.values_);
        to.insert(to.end(), from.begin(), from.end());
        if constexpr (std::is_same_v<T, std::string_view>) {
            other_texts_.push_back(std::move(other.texts_));
            std::ranges::move(other.other_texts_, std::back_inserter(other_texts_));
        }
    });
    size_ += other.size_;
    other = Column(type_);
}

void Column::reserve(std::size_t rows) {
    dispatch(type_.physical(), [&]<class T>() { std::get_if<std::vector<T>>(&values_)->reserve(rows); });
}

void Column::append_null() {
    if (validity_.empty())
        validity_.resize(size_, 1);
    validity_.push_back(0);
    dispatch(type_.physical(), [&]<class T>() { std::get_if<std::vector<T>>(&values_)->emplace_back(); });
    ++size_;
}

bool Column::same(std::size_t row, const Vector& vector, std::size_t vector_row) const {
    const bool valid = is_valid(row);
    if (valid != vector.is_valid(vector_row))
        return false;
    if (!valid)
        return true;
    return dispatch(type_.physical(),
                    [&]<class T>() { return equal<T>(values<T>()[row], vector.at<T>(vector_row)); });
}

std::weak_ordering Column::order_of(std::size_t a, std::size_t b) const {
    return dispatch(type_.physical(), [&]<class T>() { return order<T>(values<T>()[a], values<T>()[b]); });
}

Vector Column::slice(const std::shared_ptr<const Column>& column, std::size_t begin, std::size_t count) {
    if (count == 0)
        return Vector::create(column->type_, 0);
    const std::uint8_t* const validity =
        column->validity_.empty() ? nullptr : column->validity_.data() + begin;
    return dispatch(column->type_.physical(), [&]<class T>() {
        return Vector::view(column->type_, column->values<T>().data() + begin, validity, column);
    });
}

Vector Column::gather(const std::shared_ptr<const Column>& column, std::span<const std::uint32_t> rows) {
    Vector result = Vector::create(column->type_, rows.size());
    dispatch(column->type_.physical(), [&]<class T>() {
        T* const to = result.mutable_values<T>();
        for (std::size_t index = 0; index < rows.size(); ++index)
            to[index] = column->values<T>()[rows[index]];
    });
    if (!column->validity_.empty()) {
        std::uint8_t* const validity = result.mutable_validity();
        for (std::size_t index = 0; index < rows.size(); ++index)
            validity[index] = column->validity_[rows[index]];
    }
    result.keep(column);
    return result;
}

Vector Column::gather_or_null(const std::shared_ptr<const Column>& column,
                              std::span<const std::uint32_t> rows) {
    Vector result = Vector::create(column->type_, rows.size());
    std::uint8_t* const validity = result.mutable_validity();
    dispatch(column->type_.physical(), [&]<class T>() {
        T* const to = result.mutable_values<T>();
        for (std::size_t index = 0; index < rows.size(); ++index) {
            if (rows[index] == no_row || !column->is_valid(rows[index])) {
                validity[index] = 0;
            } else {
                to[index] = column->values<T>()[rows[index]];
            }
        }
    });
    result.keep(column);
    return result;
}

RowStore::RowStore(const std::vector<Type>& types) {
    columns_.reserve(types.size());
    for (const Type& type : types)
        columns_.push_back(std::make_shared<Column>(type));
    shared_.assign(columns_.begin(), columns_.end());
}

void RowStore::append(const DataChunk& chunk) {
    for (std::size_t index = 0; index < columns_.size(); ++index)
        columns_[index]->append(chunk.columns[index], chunk.selection);
    rows_ += chunk.selection.count();
}

} // namespace quarry

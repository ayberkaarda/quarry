#include "engine/common/vector.hpp"

#include <algorithm>
#include <iterator>

namespace quarry {

Vector Vector::create(Type type, std::size_t size) {
    Vector result;
    result.type_ = type;
    result.size_ = size;
    dispatch(type.physical(), [&]<class T>() {
        auto values = std::make_shared<T[]>(size); // NOLINT(modernize-avoid-c-arrays)
        result.values_ = values.get();
        result.owners_.push_back(std::move(values));
    });
    return result;
}

Vector Vector::null(Type type) {
    Vector result = create(type, 1);
    result.constant_ = true;
    result.mutable_validity()[0] = 0;
    return result;
}

Vector Vector::text(std::string_view value) {
    auto arena = std::make_shared<TextArena>();
    Vector result = constant(Type{TypeId::varchar}, arena->add(value));
    result.keep(std::move(arena));
    return result;
}

Vector Vector::view(Type type, const void* values, const std::uint8_t* validity, Owner owner) {
    Vector result;
    result.type_ = type;
    result.values_ = values;
    result.validity_ = validity;
    result.owners_.push_back(std::move(owner));
    return result;
}

std::uint8_t* Vector::mutable_validity() {
    if (validity_ == nullptr) {
        auto validity =
            std::make_shared<std::uint8_t[]>(size_, std::uint8_t{1}); // NOLINT(modernize-avoid-c-arrays)
        validity_ = validity.get();
        owners_.push_back(std::move(validity));
    }
    return const_cast<std::uint8_t*>(validity_); // NOLINT(cppcoreguidelines-pro-type-const-cast)
}

void Vector::keep_texts_of(const Vector& other) {
    if (other.type_.physical() == PhysicalType::text)
        std::ranges::copy(other.owners_, std::back_inserter(owners_));
}

Vector Vector::as(Type type) const {
    Vector result = *this;
    result.type_ = type;
    return result;
}

Vector Vector::with_validity(const std::uint8_t* validity, Owner owner) const {
    Vector result = *this;
    result.validity_ = validity;
    result.keep(std::move(owner));
    return result;
}

Vector Vector::from(std::size_t begin) const {
    Vector result = *this;
    if (constant_ || begin == 0)
        return result;
    dispatch(type_.physical(), [&]<class T>() { result.values_ = values<T>() + begin; });
    if (validity_ != nullptr)
        result.validity_ = validity_ + begin;
    return result;
}

Vector Vector::gather(std::span<const std::uint32_t> rows) const {
    if (constant_)
        return *this;
    Vector result = create(type_, rows.size());
    dispatch(type_.physical(), [&]<class T>() {
        T* const to = result.mutable_values<T>();
        for (std::size_t index = 0; index < rows.size(); ++index)
            to[index] = values<T>()[rows[index]];
    });
    if (validity_ != nullptr) {
        std::uint8_t* const validity = result.mutable_validity();
        for (std::size_t index = 0; index < rows.size(); ++index)
            validity[index] = validity_[rows[index]];
    }
    result.keep_texts_of(*this);
    return result;
}

char* TextArena::allocate(std::size_t size) {
    static constexpr std::size_t block_size = std::size_t{64} * 1'024;
    if (capacity_ - used_ < size) {
        capacity_ = std::max(size, blocks_.empty() ? std::size_t{256} : block_size);
        blocks_.push_back(std::make_unique<char[]>(capacity_)); // NOLINT(modernize-avoid-c-arrays)
        used_ = 0;
    }
    char* const place = blocks_.empty() ? nullptr : blocks_.back().get() + used_;
    used_ += size;
    bytes_ += size;
    return place;
}

std::string_view TextArena::add(std::string_view text) {
    if (text.empty())
        return {};
    char* const place = allocate(text.size());
    std::ranges::copy(text, place);
    return {place, text.size()};
}

} // namespace quarry

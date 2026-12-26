#include "engine/common/vector.hpp"

#include "engine/common/values.hpp"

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

void Vector::copy_texts() {
    if (type_.physical() != PhysicalType::text)
        return;
    auto arena = std::make_shared<TextArena>();
    for (std::string_view& text : std::span(mutable_values<std::string_view>(), size_))
        text = arena->add(text);
    keep(std::move(arena));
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

std::size_t TextArena::next_block(std::size_t size) const {
    // The first ones are small, because there can be thousands of columns or partitions.
    static constexpr std::size_t smallest = 256;
    static constexpr std::size_t largest = std::size_t{64} * 1'024;
    const std::size_t usual = blocks_.empty() ? smallest : std::min(blocks_.back().capacity * 2, largest);
    return std::max(size, usual);
}

void TextArena::add_block(std::size_t size) {
    const std::size_t capacity = next_block(size);
    blocks_.push_back({std::make_unique_for_overwrite<char[]>(capacity), // NOLINT(modernize-avoid-c-arrays)
                       0, capacity});
    memory_ += capacity;
}

char* TextArena::allocate(std::size_t size) {
    if (room() < size)
        add_block(size);
    if (blocks_.empty())
        return nullptr;
    Block& block = blocks_.back();
    char* const place = block.bytes.get() + block.used;
    block.used += size;
    bytes_ += size;
    return place;
}

std::size_t TextArena::known_slots(std::size_t more) const {
    std::size_t slots = known_.size();
    while (more > 0 && (known_count_ + more) * 2 > slots)
        slots = std::max<std::size_t>(slots * 2, 16);
    return slots;
}

std::size_t TextArena::cost_of(std::size_t size) const {
    const std::size_t block = room() < size ? next_block(size) : 0;
    return block + (known_slots(size / long_text) - known_.size()) * sizeof(Known);
}

void TextArena::prepare(std::size_t size) {
    if (room() < size)
        add_block(size);
}

std::string_view TextArena::copy(std::string_view text) {
    char* const place = allocate(text.size());
    std::ranges::copy(text, place);
    return {place, text.size()};
}

std::string_view TextArena::add(std::string_view text) {
    if (text.empty())
        return {};
    if (text != last_)
        last_ = text.size() < long_text ? copy(text) : add_long(text);
    return last_;
}

std::string_view TextArena::add_long(std::string_view text) {
    if (known_count_ * 2 >= known_.size())
        grow_known();
    const std::uint64_t hash = quarry::hash(text);
    // Somebody can choose texts whose hashes are alike. Then some are copied twice,
    // but no search takes long.
    static constexpr std::size_t most_steps = 16;
    const std::size_t mask = known_.size() - 1;
    for (std::size_t step = 0; step < most_steps; ++step) {
        Known& slot = known_[(static_cast<std::size_t>(hash) + step) & mask];
        if (slot.text.empty()) {
            slot = {hash, copy(text)};
            ++known_count_;
            return slot.text;
        }
        if (slot.hash == hash && slot.text == text)
            return slot.text;
    }
    return copy(text);
}

void TextArena::grow_known() {
    std::vector<Known> larger(std::max<std::size_t>(known_.size() * 2, 16));
    const std::size_t mask = larger.size() - 1;
    for (const Known& known : known_) {
        if (known.text.empty())
            continue;
        std::size_t at = static_cast<std::size_t>(known.hash) & mask;
        while (!larger[at].text.empty())
            at = (at + 1) & mask;
        larger[at] = known;
    }
    known_ = std::move(larger);
}

} // namespace quarry

#include "engine/exec/row_table.hpp"

#include "engine/common/values.hpp"
#include "engine/exec/kernels.hpp"

namespace quarry::exec {

RowTable::RowTable(const std::vector<Type>& types) : slots_(1'024) {
    columns_.reserve(types.size());
    for (const Type& type : types)
        columns_.push_back(std::make_shared<Column>(type));
}

bool RowTable::same(std::size_t number, const std::vector<Vector>& keys, std::size_t row) const {
    for (std::size_t index = 0; index < keys.size(); ++index) {
        if (!columns_[index]->same(number, keys[index], row))
            return false;
    }
    return true;
}

void RowTable::grow() {
    slots_.assign(slots_.size() * 2, 0);
    const std::size_t mask = slots_.size() - 1;
    for (std::size_t number = 0; number < hashes_.size(); ++number) {
        std::size_t slot = hashes_[number] & mask;
        while (slots_[slot] != 0)
            slot = (slot + 1) & mask;
        slots_[slot] = static_cast<std::uint32_t>(number + 1);
    }
}

void RowTable::find_or_add(const std::vector<Vector>& keys, const SelectionVector& selection,
                           std::vector<std::uint32_t>& numbers, std::vector<std::uint32_t>* added) {
    std::vector<std::uint64_t> hashes(selection.count(), 0);
    for (const Vector& key : keys) {
        dispatch(key.type().physical(), [&]<class T>() {
            const Reader<T> values(key);
            for (std::size_t index = 0; index < hashes.size(); ++index) {
                const std::size_t row = selection[index];
                static constexpr std::uint64_t null = 0x9ae1'6a3b'2f90'404fU;
                hashes[index] = mix(hashes[index], key.is_valid(row) ? hash(values[row]) : null);
            }
        });
    }
    numbers.resize(selection.count());
    for (std::size_t index = 0; index < hashes.size(); ++index) {
        const std::size_t row = selection[index];
        const std::uint64_t hash = hashes[index];
        std::size_t slot = hash & (slots_.size() - 1);
        while (slots_[slot] != 0) {
            const std::size_t number = slots_[slot] - 1;
            if (hashes_[number] == hash && same(number, keys, row))
                break;
            slot = (slot + 1) & (slots_.size() - 1);
        }
        if (slots_[slot] != 0) {
            numbers[index] = slots_[slot] - 1;
            continue;
        }
        numbers[index] = static_cast<std::uint32_t>(hashes_.size());
        hashes_.push_back(hash);
        slots_[slot] = static_cast<std::uint32_t>(hashes_.size());
        const SelectionVector one = SelectionVector::of({static_cast<std::uint32_t>(row)});
        for (std::size_t column = 0; column < keys.size(); ++column)
            columns_[column]->append(keys[column], one);
        if (added != nullptr)
            added->push_back(static_cast<std::uint32_t>(row));
        if (hashes_.size() * 2 > slots_.size())
            grow();
    }
}

} // namespace quarry::exec

#pragma once

#include "engine/common/column.hpp"

#include <cstdint>
#include <memory>
#include <vector>

namespace quarry::exec {

/// Numbers different rows in the order in which they are first seen. Nulls are
/// equal to each other.
class RowTable {
  public:
    explicit RowTable(const std::vector<Type>& types);

    [[nodiscard]] std::size_t size() const { return hashes_.size(); }
    [[nodiscard]] const std::vector<std::shared_ptr<Column>>& columns() const { return columns_; }

    /// Gives the number of each selected row. If `added` is there, it gets the
    /// selected rows that were new.
    void find_or_add(const std::vector<Vector>& keys, const SelectionVector& selection,
                     std::vector<std::uint32_t>& numbers, std::vector<std::uint32_t>* added = nullptr);

  private:
    [[nodiscard]] bool same(std::size_t number, const std::vector<Vector>& keys, std::size_t row) const;
    void grow();

    std::vector<std::shared_ptr<Column>> columns_;
    std::vector<std::uint64_t> hashes_; // of each number
    std::vector<std::uint32_t> slots_;  // number + 1, or 0; the size is a power of two
};

} // namespace quarry::exec

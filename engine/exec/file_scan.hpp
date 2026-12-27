#pragma once

#include "engine/bind/plan.hpp"
#include "engine/exec/pipeline.hpp"

#include <cstddef>
#include <memory>
#include <optional>
#include <vector>

namespace quarry::exec {

/// Reads a table from its file and keeps the rows for which all conditions are true,
/// in the same way as a filter behind a scan. A morsel is a row group, or a part of one if the
/// table has few of them for the workers.
///
/// Conditions are looked at in their order. As long as none of them can fail, they
/// leave out row groups by their zone maps, and decide for each different value once
/// if a segment has codes. A condition that can fail sees the same rows as in a
/// filter: a row group is only left out because of conditions in front of it.
class FileSource : public Source {
  public:
    /// The steps are the ones of the scan and of its filter, if there is one.
    FileSource(const bind::Scan& scan, const std::vector<bind::Expression>& conditions,
               const Execution& execution, std::optional<std::size_t> step,
               std::optional<std::size_t> filter_step);
    ~FileSource() override;

    [[nodiscard]] std::uint64_t morsels() const override;
    [[nodiscard]] Result<std::unique_ptr<MorselWork>> open(Worker& worker, Sink& next,
                                                           const Stage& stage) override;

    struct Shape;

  private:
    std::unique_ptr<Shape> shape_;
};

} // namespace quarry::exec

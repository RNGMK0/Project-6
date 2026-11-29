#pragma once

#include "project6/descriptor_table.hpp"

#include <cstddef>
#include <span>
#include <vector>

namespace project6::rhi {

// Windows backend. The table index is the root parameter index. A table uses
// one heap, so sampler ranges have a separate table from SRV, UAV and CBV ranges.
[[nodiscard]] std::vector<std::byte> serialize_d3d12_descriptor_tables(
    std::span<const DescriptorTable> tables, bool allow_input_assembler = false);

} // namespace project6::rhi

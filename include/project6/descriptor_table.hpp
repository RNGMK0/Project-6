#pragma once

#include <cstdint>
#include <limits>
#include <span>

namespace project6::rhi {

enum class DescriptorKind {
    ShaderResource,
    UnorderedAccess,
    ConstantBuffer,
    Sampler,
};

enum class ShaderVisibility {
    All,
    Vertex,
    Hull,
    Domain,
    Geometry,
    Pixel,
};

inline constexpr auto append_descriptor_range = (std::numeric_limits<std::uint32_t>::max)();
inline constexpr auto unbounded_descriptor_count = (std::numeric_limits<std::uint32_t>::max)();

struct DescriptorTableRange {
    DescriptorKind kind;
    std::uint32_t count;
    std::uint32_t base_register;
    std::uint32_t register_space;
    // Slot offset relative to the table base. Append follows the previous range.
    std::uint32_t offset = append_descriptor_range;
};

struct DescriptorTable {
    std::span<const DescriptorTableRange> ranges;
    ShaderVisibility visibility = ShaderVisibility::All;
};

} // namespace project6::rhi

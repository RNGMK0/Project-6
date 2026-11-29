#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>

namespace project6::inspection {

inline constexpr std::size_t native_uint32_vertex_file_offset = 0x688cd3c;
inline constexpr std::size_t native_uint32_vertex_container_bytes = 0x3e0;

struct NativeVertexLowering {
    std::string_view hlsl;
    std::string_view entry_point;
    std::string_view profile;
};

// Windows. Only the complete original container from the trace-linked draw is
// accepted. Before execution, the caller must validate the raw root SRV reads
// against the bound backing and the draw's vertex ID range.
[[nodiscard]] NativeVertexLowering lower_native_vertex_shader(std::span<const std::byte> dxbc);

// Validates the complete readable ranges for a non-indexed draw. The same
// bytes must remain unchanged until the draw finishes using the root SRV.
[[nodiscard]] bool validate_native_vertex_shader_backing(std::span<const std::byte> bytes,
    std::uint32_t first_vertex, std::uint32_t vertex_count) noexcept;

} // namespace project6::inspection

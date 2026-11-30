#pragma once

#include <cstddef>
#include <span>
#include <string_view>

namespace project6::inspection {

inline constexpr std::size_t native_float32_pixel_file_offset = 0x688f535;
inline constexpr std::size_t native_float32_pixel_container_bytes = 0x39c;
inline constexpr std::size_t native_uint32_pixel_file_offset = 0x688d66f;
inline constexpr std::size_t native_uint32_pixel_container_bytes = 0x3a4;
inline constexpr std::size_t native_alpha8_pixel_file_offset = 0x688e86f;
inline constexpr std::size_t native_alpha8_pixel_container_bytes = 0x3c4;

enum class NativePixelExport {
    Float32R,
    UInt32R,
    Abgr32A8,
};

struct NativePixelLowering {
    std::string_view hlsl;
    std::string_view entry_point;
    std::string_view profile;
    std::string_view target_format;
};

// Windows. Takes one complete DXBC container. The caller selects the export
// variant, since the same source carries other Xbox render-target variants.
// An unsupported container or export variant throws std::invalid_argument.
[[nodiscard]] NativePixelLowering lower_native_pixel_shader(
    std::span<const std::byte> dxbc, NativePixelExport export_variant);

} // namespace project6::inspection

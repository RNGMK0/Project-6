#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace project6::xbox {

enum class TextureDimension : std::uint8_t {
  Tex1D = 0,
  Tex2D = 1,
  Tex3D = 2,
};

enum class SwizzleMode : std::uint32_t {
  Linear = 0,
  Sw256BS = 1,
  Sw256BD = 2,
  Sw256BR = 3,
  Sw4KBZ = 4,
  Sw4KBS = 5,
  Sw4KBD = 6,
  Sw4KBR = 7,
  Sw64KBZ = 8,
  Sw64KBS = 9,
  Sw64KBD = 10,
  Sw64KBR = 11,
  Sw64KBZT = 16,
  Sw64KBST = 17,
  Sw64KBDT = 18,
  Sw64KBRT = 19,
  Sw4KBZX = 20,
  Sw4KBSX = 21,
  Sw4KBDX = 22,
  Sw4KBRX = 23,
  Sw64KBZX = 24,
  Sw64KBSX = 25,
  Sw64KBDX = 26,
  Sw64KBRX = 27,
};

struct DxgiFormatLayoutInfo {
  std::uint32_t element_bytes = 0;
  std::uint32_t block_dim = 1;
  bool has_stencil = false;
};

struct TextureDesc {
  TextureDimension dimension = TextureDimension::Tex2D;
  std::uint32_t width = 0;
  std::uint32_t height = 1;
  std::uint32_t depth_or_array = 1;
  std::uint32_t mip_levels = 1;
  std::uint32_t dxgi_format = 28;
  std::uint32_t sample_count = 1;
  SwizzleMode swizzle = SwizzleMode::Linear;
};

struct MipTailLocation {
  std::uint64_t offset = 0;
  std::uint32_t x = 0;
  std::uint32_t y = 0;
  std::uint32_t z = 0;
};

struct MipLevelLayout {
  std::uint64_t offset = 0;
  std::uint32_t width_elements = 0;
  std::uint32_t height_elements = 0;
  std::uint32_t depth = 1;
  std::uint32_t pitch_elements = 0;
  std::uint32_t rows = 0;
  std::optional<MipTailLocation> tail;
};

enum class LayoutError {
  None = 0,
  InvalidDescription,
  UnsupportedSwizzleOrSamples,
  InvalidSubresource,
  BufferTooSmall,
};

struct PlaneLayoutResult {
  LayoutError error = LayoutError::None;
  std::uint32_t element_bytes = 0;
  std::uint32_t block_dim = 1;
  std::uint32_t slices = 1;
  std::uint32_t block_width = 1;
  std::uint32_t block_height = 1;
  std::uint32_t block_depth = 1;
  std::uint32_t first_tail_mip = 0;
  std::uint64_t size_bytes = 0;
  std::uint64_t slice_size_bytes = 0;
  std::uint64_t alignment_bytes = 1;
  std::vector<MipLevelLayout> mips;
  std::uint64_t x_masks[16] = {};
  std::uint64_t y_masks[16] = {};
  std::uint64_t z_masks[16] = {};
  std::uint32_t x_bits_in_block = 0;
  std::uint32_t y_bits_in_block = 0;
  std::uint32_t z_bits_in_block = 0;
  bool is_3d = false;
  bool is_linear = true;
  bool addressable = true;

  /// Total byte span needed when only `[first_mip .. mips.size())` are resident.
  [[nodiscard]] std::uint64_t bytes_from_mip(std::uint32_t first_mip) const noexcept;

  /// Byte offset within this plane of `(mip, x, y, slice_or_z)`.
  [[nodiscard]] std::optional<std::uint64_t> element_offset(std::uint32_t mip,
                                                            std::uint32_t x,
                                                            std::uint32_t y,
                                                            std::uint32_t slice_or_z) const noexcept;

  /// Copies one subresource from Xbox tiled memory into linear rows.
  [[nodiscard]] LayoutError detile(std::span<const std::byte> tiled,
                                   std::uint32_t mip,
                                   std::uint32_t slice,
                                   std::span<std::byte> linear,
                                   std::size_t row_pitch,
                                   std::size_t depth_pitch) const noexcept;

  /// Copies one subresource from linear rows into Xbox tiled memory.
  [[nodiscard]] LayoutError tile(std::span<std::byte> tiled,
                                 std::uint32_t mip,
                                 std::uint32_t slice,
                                 std::span<const std::byte> linear,
                                 std::size_t row_pitch,
                                 std::size_t depth_pitch) const noexcept;
};

struct TexturePlane {
  std::uint64_t offset = 0;
  bool is_stencil = false;
  PlaneLayoutResult layout;
};

struct XboxTextureLayout {
  LayoutError error = LayoutError::None;
  std::uint64_t total_size = 0;
  std::uint64_t alignment = 1;
  std::vector<TexturePlane> planes;
};

[[nodiscard]] std::optional<DxgiFormatLayoutInfo> lookup_dxgi_format_layout(std::uint32_t dxgi_format) noexcept;

[[nodiscard]] XboxTextureLayout compute_texture_layout(const TextureDesc& desc);

}  // namespace project6::xbox

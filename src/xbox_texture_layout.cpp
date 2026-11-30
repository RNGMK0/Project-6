#include "project6/xbox_texture_layout.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <limits>

namespace project6::xbox {

namespace {

constexpr std::uint32_t div_ceil_u32(std::uint32_t a, std::uint32_t b) noexcept {
  return (a + b - 1U) / b;
}

constexpr std::uint64_t align_up_u64(std::uint64_t v, std::uint64_t align) noexcept {
  if (align <= 1ULL) {
    return v;
  }
  const std::uint64_t rem = v % align;
  return rem == 0ULL ? v : v + (align - rem);
}

constexpr std::uint32_t align_up_u32(std::uint32_t v, std::uint32_t align) noexcept {
  if (align <= 1U) {
    return v;
  }
  const std::uint32_t rem = v % align;
  return rem == 0U ? v : v + (align - rem);
}

struct SwizzleFamily {
  enum class Kind { Linear, Standard, Display, DepthOrRotated };
  Kind kind = Kind::Linear;
  std::uint32_t block_log2 = 8;
  bool normalized_addressable = true;
};

constexpr std::optional<SwizzleFamily> classify_swizzle(SwizzleMode mode) noexcept {
  const std::uint32_t raw = static_cast<std::uint32_t>(mode);
  if (raw == 0U) {
    return SwizzleFamily{SwizzleFamily::Kind::Linear, 0U, true};
  }
  if (raw > 27U || (raw >= 12U && raw <= 15U)) {
    return std::nullopt;
  }
  // Map _T / _X variants onto base 256B/4KB/64KB families while keeping Z/R flagged non-addressable.
  const std::uint32_t base = (raw >= 20U) ? (raw - 16U) : (raw >= 16U ? (raw - 8U) : raw);
  const std::uint32_t blk_log2 = (base <= 3U) ? 8U : (base <= 7U ? 12U : 16U);
  const std::uint32_t rem = base % 4U;
  if (rem == 1U) {
    return SwizzleFamily{SwizzleFamily::Kind::Standard, blk_log2, true};
  }
  if (rem == 2U) {
    return SwizzleFamily{SwizzleFamily::Kind::Display, blk_log2, true};
  }
  return SwizzleFamily{SwizzleFamily::Kind::DepthOrRotated, blk_log2, false};
}

constexpr bool is_bc_format(std::uint32_t fmt) noexcept {
  return (fmt >= 70U && fmt <= 84U) || (fmt >= 94U && fmt <= 99U);
}

struct BitSpec {
  std::array<std::uint8_t, 8> x = {};
  std::uint32_t nx = 0;
  std::array<std::uint8_t, 8> y = {};
  std::uint32_t ny = 0;
  std::array<std::uint8_t, 8> z = {};
  std::uint32_t nz = 0;
};

BitSpec build_bit_spec(bool is_3d,
                       SwizzleFamily::Kind kind,
                       std::uint32_t bpe_log2,
                       std::uint32_t block_log2) noexcept {
  BitSpec spec;
  if (!is_3d) {
    // Low 8-bit micro-tile pattern verified against GDKX xg_xs.dll + Navi21 addrlib.
    static constexpr std::array<std::array<std::uint8_t, 4>, 5> kStd2DX = {{
        {0, 1, 2, 3},
        {1, 2, 3, 7},
        {2, 3, 7, 0},
        {3, 6, 7, 0},
        {6, 7, 0, 0},
    }};
    static constexpr std::array<std::uint8_t, 5> kStd2DXCnt = {4, 4, 3, 3, 2};
    static constexpr std::array<std::array<std::uint8_t, 4>, 5> kStd2DY = {{
        {4, 5, 6, 7},
        {4, 5, 6, 0},
        {4, 5, 6, 0},
        {4, 5, 0, 0},
        {4, 5, 0, 0},
    }};
    static constexpr std::array<std::uint8_t, 5> kStd2DYCnt = {4, 3, 3, 2, 2};

    static constexpr std::array<std::array<std::uint8_t, 4>, 5> kDisp2DX = {{
        {0, 1, 2, 6},
        {1, 2, 3, 7},
        {2, 3, 6, 0},
        {3, 5, 6, 0},
        {4, 6, 0, 0},
    }};
    static constexpr std::array<std::array<std::uint8_t, 4>, 5> kDisp2DY = {{
        {4, 3, 5, 7},
        {4, 5, 6, 0},
        {4, 5, 7, 0},
        {4, 7, 0, 0},
        {5, 7, 0, 0},
    }};

    const bool use_disp = (kind == SwizzleFamily::Kind::Display);
    const auto& tx = use_disp ? kDisp2DX[bpe_log2] : kStd2DX[bpe_log2];
    const auto& ty = use_disp ? kDisp2DY[bpe_log2] : kStd2DY[bpe_log2];
    for (std::uint32_t i = 0; i < kStd2DXCnt[bpe_log2]; ++i) {
      spec.x[spec.nx++] = tx[i];
    }
    for (std::uint32_t i = 0; i < kStd2DYCnt[bpe_log2]; ++i) {
      spec.y[spec.ny++] = ty[i];
    }
    if (block_log2 >= 12U) {
      spec.y[spec.ny++] = 8U;
      spec.x[spec.nx++] = 9U;
      spec.y[spec.ny++] = 10U;
      spec.x[spec.nx++] = 11U;
    }
    if (block_log2 >= 16U) {
      spec.y[spec.ny++] = 12U;
      spec.x[spec.nx++] = 13U;
      spec.y[spec.ny++] = 14U;
      spec.x[spec.nx++] = 15U;
    }
    return spec;
  }

  // 3D Standard block bit pattern (`4KB_S` / `64KB_S`), verified against xg_xs.dll + addrlib.
  static constexpr std::array<std::array<std::uint8_t, 3>, 5> kStd3DX = {{
      {0, 1, 6},
      {1, 6, 0},
      {2, 6, 0},
      {3, 6, 0},
      {6, 0, 0},
  }};
  static constexpr std::array<std::uint8_t, 5> kStd3DXCnt = {3, 2, 2, 2, 1};
  static constexpr std::array<std::array<std::uint8_t, 2>, 5> kStd3DY = {{
      {3, 5},
      {3, 5},
      {3, 5},
      {5, 0},
      {5, 0},
  }};
  static constexpr std::array<std::uint8_t, 5> kStd3DYCnt = {2, 2, 2, 1, 1};
  static constexpr std::array<std::array<std::uint8_t, 2>, 5> kStd3DZ = {{
      {2, 4},
      {2, 4},
      {4, 0},
      {4, 0},
      {4, 0},
  }};
  static constexpr std::array<std::uint8_t, 5> kStd3DZCnt = {2, 2, 1, 1, 1};

  for (std::uint32_t i = 0; i < kStd3DXCnt[bpe_log2]; ++i) {
    spec.x[spec.nx++] = kStd3DX[bpe_log2][i];
  }
  for (std::uint32_t i = 0; i < kStd3DYCnt[bpe_log2]; ++i) {
    spec.y[spec.ny++] = kStd3DY[bpe_log2][i];
  }
  for (std::uint32_t i = 0; i < kStd3DZCnt[bpe_log2]; ++i) {
    spec.z[spec.nz++] = kStd3DZ[bpe_log2][i];
  }
  // Bits 7..15 cycle (z, y, x) cleanly!
  spec.z[spec.nz++] = 7U;
  spec.y[spec.ny++] = 8U;
  spec.x[spec.nx++] = 9U;
  spec.z[spec.nz++] = 10U;
  spec.y[spec.ny++] = 11U;
  if (block_log2 >= 16U) {
    spec.x[spec.nx++] = 12U;
    spec.z[spec.nz++] = 13U;
    spec.y[spec.ny++] = 14U;
    spec.x[spec.nx++] = 15U;
  }
  return spec;
}

template <std::size_t N>
void fill_coord_masks(const std::array<std::uint8_t, 8>& bits,
                      std::uint32_t count,
                      std::uint64_t (&masks)[N]) noexcept {
  for (std::uint32_t b = 0; b < count; ++b) {
    masks[b] = 1ULL << bits[b];
  }
  // Spread bits via PDEP-equivalent LUT or scalar mask accumulation stays Branch-free.
}

std::uint64_t scatter_bits(std::uint32_t coord,
                           const std::uint64_t* masks,
                           std::uint32_t count) noexcept {
  std::uint64_t out = 0ULL;
  for (std::uint32_t i = 0; i < count; ++i) {
    if ((coord >> i) & 1U) {
      out |= masks[i];
    }
  }
  return out;
}

// Element sizes are 1/2/4/8/16 bytes. A constant-size copy inlines, while memcpy(dst, src, n) with a
// runtime n becomes an out-of-line call per texel, which dominated the old per-element loop.
inline void copy_element(std::byte* dst, const std::byte* src, std::size_t n) noexcept {
  switch (n) {
  case 1: dst[0] = src[0]; break;
  case 2: std::memcpy(dst, src, 2); break;
  case 4: std::memcpy(dst, src, 4); break;
  case 8: std::memcpy(dst, src, 8); break;
  case 16: std::memcpy(dst, src, 16); break;
  default: std::memcpy(dst, src, n); break;
  }
}

constexpr std::uint32_t padded_mip_dim(std::uint32_t mip0_elements, std::uint32_t mip) noexcept {
  if (mip0_elements <= 1U || mip >= 32U) {
    return 1U;
  }
  return ((mip0_elements - 1U) >> mip) + 1U;
}

PlaneLayoutResult compute_plane(TextureDimension dim,
                                std::uint32_t width,
                                std::uint32_t height,
                                std::uint32_t depth_or_array,
                                std::uint32_t mip_levels,
                                std::uint32_t element_bytes,
                                std::uint32_t block_dim,
                                std::uint32_t samples,
                                SwizzleMode swizzle) {
  PlaneLayoutResult res;
  res.element_bytes = element_bytes;
  res.block_dim = block_dim;
  res.is_3d = (dim == TextureDimension::Tex3D);
  const auto fam = classify_swizzle(swizzle);
  if (!fam.has_value() || width == 0U || height == 0U || depth_or_array == 0U || mip_levels == 0U ||
      mip_levels > 16U || !std::has_single_bit(element_bytes) || element_bytes > 16U ||
      !std::has_single_bit(samples) || samples > 8U) {
    res.error = LayoutError::InvalidDescription;
    return res;
  }
  if (dim == TextureDimension::Tex1D && (height != 1U || block_dim != 1U || samples != 1U)) {
    res.error = LayoutError::InvalidDescription;
    return res;
  }
  if (samples > 1U && (dim != TextureDimension::Tex2D || block_dim > 1U || mip_levels != 1U ||
                       fam->kind == SwizzleFamily::Kind::Linear)) {
    res.error = LayoutError::InvalidDescription;
    return res;
  }

  const std::uint32_t elem_log2 = static_cast<std::uint32_t>(std::countr_zero(element_bytes));
  res.is_linear = (fam->kind == SwizzleFamily::Kind::Linear);
  const bool is_thick = res.is_3d && (fam->kind == SwizzleFamily::Kind::Standard ||
                                      fam->kind == SwizzleFamily::Kind::Display);

  if (res.is_linear && block_dim > 1U) {
    res.error = LayoutError::UnsupportedSwizzleOrSamples;
    return res;
  }

  if (res.is_3d && !is_thick && fam->kind != SwizzleFamily::Kind::Linear) {
    // Non-thick 3D swizzle modes (_Z, _Z_X, _R_X, 256B) are non-addressable on host.
    res.addressable = false;
  }
  if (!fam->normalized_addressable || samples > 1U || (dim == TextureDimension::Tex1D && !res.is_linear)) {
    res.addressable = false;
  }

  const std::uint32_t mip0_w = div_ceil_u32(width, block_dim);
  const std::uint32_t mip0_h = (dim == TextureDimension::Tex1D) ? 1U : div_ceil_u32(height, block_dim);
  struct MipTemp {
    std::uint32_t w_el = 0;
    std::uint32_t h_el = 0;
    std::uint32_t d = 1;
    std::uint32_t pad_w = 0;
    std::uint32_t pad_h = 0;
    std::uint32_t pad_d = 1;
  };
  std::vector<MipTemp> dims(mip_levels);
  for (std::uint32_t m = 0U; m < mip_levels; ++m) {
    const std::uint32_t w_px = (m < 32U) ? std::max(1U, width >> m) : 1U;
    const std::uint32_t h_px = (dim == TextureDimension::Tex1D)
                                   ? 1U
                                   : ((m < 32U) ? std::max(1U, height >> m) : 1U);
    const std::uint32_t d_px = res.is_3d ? ((m < 32U) ? std::max(1U, depth_or_array >> m) : 1U) : 1U;
    dims[m] = MipTemp{
        div_ceil_u32(w_px, block_dim),
        div_ceil_u32(h_px, block_dim),
        d_px,
        padded_mip_dim(mip0_w, m),
        (dim == TextureDimension::Tex1D) ? 1U : padded_mip_dim(mip0_h, m),
        is_thick ? padded_mip_dim(depth_or_array, m) : 1U,
    };
  }

  if (res.is_linear) {
    res.alignment_bytes = 256ULL;
    res.first_tail_mip = mip_levels;
    res.slices = depth_or_array;
    const std::uint32_t row_align_elems = 256U / element_bytes;
    res.block_width = row_align_elems;
    res.block_height = 1U;
    res.block_depth = 1U;
    std::uint64_t offset = 0ULL;
    res.mips.resize(mip_levels);
    for (std::uint32_t i = mip_levels; i > 0U; --i) {
      const std::uint32_t m = i - 1U;
      const std::uint32_t pitch_elems = align_up_u32(dims[m].pad_w, row_align_elems);
      const std::uint64_t mip_bytes =
          static_cast<std::uint64_t>(pitch_elems) * dims[m].pad_h * element_bytes;
      res.mips[m] = MipLevelLayout{
          offset, dims[m].w_el, dims[m].h_el, dims[m].d, pitch_elems, dims[m].pad_h, std::nullopt};
      offset += mip_bytes;
    }
    res.slice_size_bytes = offset;
    res.size_bytes = res.slice_size_bytes * res.slices;
    return res;
  }

  const std::uint32_t block_log2 = fam->block_log2;
  const std::uint64_t block_bytes = 1ULL << block_log2;
  res.alignment_bytes = block_bytes;

  const BitSpec spec = build_bit_spec(is_thick, fam->kind, elem_log2, block_log2);
  res.x_bits_in_block = spec.nx;
  res.y_bits_in_block = spec.ny;
  res.z_bits_in_block = spec.nz;
  fill_coord_masks(spec.x, spec.nx, res.x_masks);
  fill_coord_masks(spec.y, spec.ny, res.y_masks);
  fill_coord_masks(spec.z, spec.nz, res.z_masks);

  const std::uint32_t bw = 1U << spec.nx;
  const std::uint32_t bh = 1U << spec.ny;
  const std::uint32_t bd = is_thick ? (1U << spec.nz) : 1U;
  res.block_width = bw;
  res.block_height = bh;
  res.block_depth = bd;

  const std::uint32_t padded_depth = align_up_u32(depth_or_array, bd);
  res.slices = padded_depth / bd;
  res.mips.resize(mip_levels);

  std::uint64_t slice_acc = 0ULL;
  if (mip_levels == 1U) {
    res.first_tail_mip = 1U;
    const std::uint32_t pitch = align_up_u32(dims[0].pad_w, bw);
    const std::uint32_t rows = align_up_u32(dims[0].pad_h, bh);
    res.mips[0] = MipLevelLayout{
        0ULL, dims[0].w_el, dims[0].h_el, dims[0].d, pitch, rows, std::nullopt};
    slice_acc = static_cast<std::uint64_t>(pitch) * rows * element_bytes * samples;
  } else {
    // GetMipTailDim + GetMaxNumMipsInTail from GFX10.3 addrlib.
    std::uint32_t tail_max_w = bw;
    std::uint32_t tail_max_h = bh;
    if (is_thick) {
      if (block_log2 % 3U == 0U) {
        tail_max_h >>= 1U;
      } else if (block_log2 % 3U == 1U) {
        tail_max_w >>= 1U;
      }
    } else {
      tail_max_w >>= 1U;
    }

    // dsMipmapHtileFix: 8-bit and 16-bit depth surfaces enter the tail with 32-bit block dims.
    std::uint32_t fixed_w = tail_max_w;
    std::uint32_t fixed_h = tail_max_h;
    const std::uint32_t raw_swz = static_cast<std::uint32_t>(swizzle);
    if (fam->kind == SwizzleFamily::Kind::DepthOrRotated && (raw_swz % 4U) == 0U && elem_log2 <= 1U) {
      static constexpr std::array<std::array<std::uint32_t, 2>, 3> kB256_2D = {{
          {16U, 16U}, {16U, 8U}, {8U, 8U},
      }};
      fixed_w /= (kB256_2D[elem_log2][0] / 8U);
      fixed_h /= (kB256_2D[elem_log2][1] / 8U);
    }

    std::uint32_t max_in_tail = 0U;
    if (block_log2 >= 12U) {
      const std::uint32_t effective = is_thick ? (block_log2 - (block_log2 - 8U) / 3U) : block_log2;
      max_in_tail = (effective <= 11U) ? (1U + (1U << (effective - 9U))) : (effective - 4U);
    }

    std::uint32_t first_tail = mip_levels;
    std::vector<std::uint64_t> std_mip_bytes(mip_levels, 0ULL);
    for (std::uint32_t m = 0U; m < mip_levels; ++m) {
      if (max_in_tail > 0U && dims[m].pad_w <= fixed_w && dims[m].pad_h <= fixed_h &&
          (mip_levels - m) <= max_in_tail) {
        first_tail = m;
        slice_acc += block_bytes / bd;
        break;
      }
      const std::uint32_t pitch = align_up_u32(dims[m].pad_w, bw);
      const std::uint32_t rows = align_up_u32(dims[m].pad_h, bh);
      const std::uint64_t one_plane = static_cast<std::uint64_t>(pitch) * rows * element_bytes;
      slice_acc += one_plane;
      std_mip_bytes[m] = one_plane * bd;
      res.mips[m] = MipLevelLayout{
          0ULL, dims[m].w_el, dims[m].h_el, dims[m].d, pitch, rows, std::nullopt};
    }
    res.first_tail_mip = first_tail;

    std::uint64_t std_offset = (first_tail < mip_levels) ? block_bytes : 0ULL;
    for (std::uint32_t i = first_tail; i > 0U; --i) {
      const std::uint32_t m = i - 1U;
      res.mips[m].offset = std_offset;
      std_offset += std_mip_bytes[m];
    }

    static constexpr std::array<std::array<std::uint32_t, 2>, 5> kMicro2D = {{
        {16U, 16U}, {16U, 8U}, {8U, 8U}, {8U, 4U}, {4U, 4U},
    }};
    static constexpr std::array<std::array<std::uint32_t, 2>, 5> kMicro3D = {{
        {8U, 4U}, {4U, 4U}, {4U, 4U}, {4U, 2U}, {2U, 2U},
    }};
    const auto& micro = is_thick ? kMicro3D[elem_log2] : kMicro2D[elem_log2];
    std::uint32_t tail_pitch = tail_max_w;
    std::uint32_t tail_rows = tail_max_h;
    for (std::uint32_t m = first_tail; m < mip_levels; ++m) {
      const std::uint32_t slot = max_in_tail - 1U - (m - first_tail);
      const std::uint32_t pattern_off = (slot > 6U) ? (16U << slot) : (slot << 8U);
      auto extract_bits = [pattern_off](std::uint32_t from) -> std::uint32_t {
        std::uint32_t val = 0U;
        for (std::uint32_t b = 0U; b < 6U; ++b) {
          val |= ((pattern_off >> (from + 2U * b)) & 1U) << b;
        }
        return val;
      };
      std::uint32_t ux = extract_bits(9U);
      std::uint32_t uy = extract_bits(8U);
      if ((block_log2 & 1U) != 0U) {
        std::swap(ux, uy);
        if ((elem_log2 & 1U) != 0U) {
          uy = (uy << 1U) | (ux & 1U);
          ux >>= 1U;
        }
      }
      const std::uint32_t tx = ux * micro[0];
      const std::uint32_t ty = uy * micro[1];
      const std::uint64_t real_off =
          scatter_bits(tx, res.x_masks, res.x_bits_in_block) |
          scatter_bits(ty, res.y_masks, res.y_bits_in_block);
      res.mips[m] = MipLevelLayout{
          0ULL,
          dims[m].w_el,
          dims[m].h_el,
          dims[m].d,
          tail_pitch,
          tail_rows,
          MipTailLocation{real_off, tx, ty, 0U},
      };
      tail_pitch = std::max(tail_pitch >> 1U, micro[0]);
      tail_rows = std::max(tail_rows >> 1U, micro[1]);
    }
  }

  const std::uint64_t slab = is_thick ? static_cast<std::uint64_t>(bd) : 1ULL;
  res.slice_size_bytes = slice_acc * slab;
  res.size_bytes = res.slice_size_bytes * res.slices;
  return res;
}

}  // namespace

std::optional<DxgiFormatLayoutInfo> lookup_dxgi_format_layout(std::uint32_t dxgi) noexcept {
  if (dxgi >= 1U && dxgi <= 4U) {
    return DxgiFormatLayoutInfo{16U, 1U, false};
  }
  if (dxgi >= 9U && dxgi <= 18U) {
    return DxgiFormatLayoutInfo{8U, 1U, false};
  }
  if ((dxgi >= 19U && dxgi <= 22U) || (dxgi >= 44U && dxgi <= 47U)) {
    return DxgiFormatLayoutInfo{4U, 1U, true};
  }
  if ((dxgi >= 23U && dxgi <= 43U) || dxgi == 67U || (dxgi >= 87U && dxgi <= 93U) ||
      dxgi == 116U || dxgi == 117U || dxgi == 189U || dxgi == 191U) {
    return DxgiFormatLayoutInfo{4U, 1U, false};
  }
  if ((dxgi >= 48U && dxgi <= 59U) || dxgi == 85U || dxgi == 86U || dxgi == 115U) {
    return DxgiFormatLayoutInfo{2U, 1U, false};
  }
  if (dxgi >= 118U && dxgi <= 120U) {
    return DxgiFormatLayoutInfo{2U, 1U, true};
  }
  if ((dxgi >= 60U && dxgi <= 65U) || dxgi == 190U) {
    return DxgiFormatLayoutInfo{1U, 1U, false};
  }
  if ((dxgi >= 70U && dxgi <= 72U) || (dxgi >= 79U && dxgi <= 81U)) {
    return DxgiFormatLayoutInfo{8U, 4U, false};
  }
  if ((dxgi >= 73U && dxgi <= 78U) || (dxgi >= 82U && dxgi <= 84U) || (dxgi >= 94U && dxgi <= 99U)) {
    return DxgiFormatLayoutInfo{16U, 4U, false};
  }
  return std::nullopt;
}

std::uint64_t PlaneLayoutResult::bytes_from_mip(std::uint32_t first_mip) const noexcept {
  if (first_mip == 0U || slices != 1U || is_3d || first_mip >= mips.size()) {
    return size_bytes;
  }
  std::uint64_t max_end = 0ULL;
  for (std::size_t m = first_mip; m < mips.size(); ++m) {
    const MipLevelLayout& ml = mips[m];
    const std::uint64_t end = ml.tail.has_value()
                                  ? alignment_bytes
                                  : ml.offset + static_cast<std::uint64_t>(ml.pitch_elements) *
                                                    ml.rows * element_bytes;
    max_end = std::max(max_end, end);
  }
  return std::min(max_end, size_bytes);
}

std::optional<std::uint64_t> PlaneLayoutResult::element_offset(
    std::uint32_t mip,
    std::uint32_t x,
    std::uint32_t y,
    std::uint32_t slice_or_z) const noexcept {
  if (!addressable || error != LayoutError::None || mip >= mips.size()) {
    return std::nullopt;
  }
  const MipLevelLayout& ml = mips[mip];
  if (x >= ml.width_elements || y >= ml.height_elements) {
    return std::nullopt;
  }
  const std::uint32_t max_z = is_3d ? ml.depth : slices;
  if (slice_or_z >= max_z) {
    return std::nullopt;
  }
  if (is_linear) {
    const std::uint64_t slice_base = static_cast<std::uint64_t>(slice_or_z) * slice_size_bytes;
    return slice_base + ml.offset +
           (static_cast<std::uint64_t>(y) * ml.pitch_elements + x) * element_bytes;
  }

  const bool is_thick = (block_depth > 1U);
  const std::uint32_t slice = is_thick ? (slice_or_z / block_depth) : slice_or_z;
  const std::uint32_t inner_z = is_thick ? (slice_or_z % block_depth) : 0U;
  const std::uint32_t eff_x = x + (ml.tail.has_value() ? ml.tail->x : 0U);
  const std::uint32_t eff_y = y + (ml.tail.has_value() ? ml.tail->y : 0U);
  const std::uint32_t bx_mask = block_width - 1U;
  const std::uint32_t by_mask = block_height - 1U;
  const std::uint32_t bz_mask = block_depth - 1U;

  const std::uint64_t block_bytes =
      static_cast<std::uint64_t>(block_width) * block_height * block_depth * element_bytes;

  std::uint64_t outer_offset = static_cast<std::uint64_t>(slice) * slice_size_bytes + ml.offset;
  if (!ml.tail.has_value()) {
    const std::uint32_t tiles_x = ml.pitch_elements / block_width;
    const std::uint64_t block_index =
        static_cast<std::uint64_t>(eff_y / block_height) * tiles_x + (eff_x / block_width);
    outer_offset += block_index * block_bytes;
  }

  const std::uint64_t intra =
      scatter_bits(eff_x & bx_mask, x_masks, x_bits_in_block) |
      scatter_bits(eff_y & by_mask, y_masks, y_bits_in_block) |
      scatter_bits(inner_z & bz_mask, z_masks, z_bits_in_block);
  return outer_offset + intra;
}

namespace {

LayoutError copy_subresource(const PlaneLayoutResult& layout,
                           std::byte* tiled_dst,
                           const std::byte* tiled_src,
                           std::size_t tiled_len,
                           std::byte* linear_dst,
                           const std::byte* linear_src,
                           std::size_t linear_len,
                           std::uint32_t mip,
                           std::uint32_t slice,
                           std::size_t row_pitch,
                           std::size_t depth_pitch,
                           bool detile) noexcept {
  if (!layout.addressable || layout.error != LayoutError::None) {
    return LayoutError::UnsupportedSwizzleOrSamples;
  }
  if (mip >= layout.mips.size()) {
    return LayoutError::InvalidSubresource;
  }
  const MipLevelLayout& ml = layout.mips[mip];
  const std::uint32_t depth = ml.depth;
  const std::uint32_t first_slice = layout.is_3d ? 0U : slice;
  if ((layout.is_3d && slice != 0U) || first_slice >= layout.slices) {
    return LayoutError::InvalidSubresource;
  }
  const std::size_t elem_bytes = layout.element_bytes;
  const std::size_t active_row_bytes = static_cast<std::size_t>(ml.width_elements) * elem_bytes;
  if (row_pitch < active_row_bytes) {
    return LayoutError::BufferTooSmall;
  }
  const std::size_t h_minus_1 = static_cast<std::size_t>(ml.height_elements - 1U);
  if (h_minus_1 > 0U && row_pitch > (std::numeric_limits<std::size_t>::max() - active_row_bytes) / h_minus_1) {
    return LayoutError::BufferTooSmall;
  }
  const std::size_t slice_bytes = h_minus_1 * row_pitch + active_row_bytes;
  if (depth > 1U && depth_pitch < slice_bytes) {
    return LayoutError::BufferTooSmall;
  }
  const std::size_t d_minus_1 = static_cast<std::size_t>(depth - 1U);
  if (d_minus_1 > 0U && depth_pitch > (std::numeric_limits<std::size_t>::max() - slice_bytes) / d_minus_1) {
    return LayoutError::BufferTooSmall;
  }
  const std::size_t linear_need = d_minus_1 * depth_pitch + slice_bytes;
  const std::uint64_t tiled_need = detile ? layout.bytes_from_mip(mip) : layout.size_bytes;
  if (linear_len < linear_need || tiled_len < tiled_need) {
    return LayoutError::BufferTooSmall;
  }

  // Linear layouts are row-contiguous on both sides, so one memcpy per row replaces a
  // per-texel element_offset() call.
  if (layout.is_linear) {
    for (std::uint32_t z = 0U; z < depth; ++z) {
      const std::uint64_t tiled_base = static_cast<std::uint64_t>(first_slice + z) *
                                       layout.slice_size_bytes + ml.offset;
      for (std::uint32_t y = 0U; y < ml.height_elements; ++y) {
        const std::size_t linear_off = static_cast<std::size_t>(z) * depth_pitch +
                                       static_cast<std::size_t>(y) * row_pitch;
        const std::uint64_t tiled_off =
            tiled_base + static_cast<std::uint64_t>(y) * ml.pitch_elements * elem_bytes;
        if (detile) {
          std::memcpy(linear_dst + linear_off, tiled_src + tiled_off, active_row_bytes);
        } else {
          std::memcpy(tiled_dst + tiled_off, linear_src + linear_off, active_row_bytes);
        }
      }
    }
    return LayoutError::None;
  }

  const std::uint32_t block_w = layout.block_width;
  const std::uint32_t block_h = layout.block_height;
  const std::uint32_t block_d = layout.block_depth;
  const std::uint32_t mask_y = block_h - 1U;
  const std::uint32_t mask_z = block_d - 1U;
  const std::uint64_t block_bytes =
      static_cast<std::uint64_t>(block_w) * block_h * block_d * elem_bytes;

  // The intra-block scatter depends only on (x, y), so it is computed once per mip instead of once
  // per texel. Mip tails keep the generic path because their coordinates carry a per-mip offset.
  // The scatter is separable in x and y, so a one-dimensional x table plus one scatter per row is
  // enough even for the 64 KB interleave (256x256 texels at one byte per texel).
  constexpr std::uint32_t kMaxBlockLine = 512U;
  if (!ml.tail.has_value() && block_w <= kMaxBlockLine) {
    std::array<std::uint32_t, kMaxBlockLine> x_intra{};
    for (std::uint32_t bx = 0U; bx < block_w; ++bx) {
      x_intra[bx] = static_cast<std::uint32_t>(
          scatter_bits(bx, layout.x_masks, layout.x_bits_in_block));
    }
    const std::uint32_t tiles_x = ml.pitch_elements / block_w;
    for (std::uint32_t z = 0U; z < depth; ++z) {
      const std::uint32_t sz = first_slice + z;
      const std::uint32_t slice_index = (block_d > 1U) ? (sz / block_d) : sz;
      const std::uint32_t inner_z = (block_d > 1U) ? (sz & mask_z) : 0U;
      const std::uint64_t slice_base =
          static_cast<std::uint64_t>(slice_index) * layout.slice_size_bytes + ml.offset;
      const std::uint32_t z_intra = static_cast<std::uint32_t>(
          scatter_bits(inner_z, layout.z_masks, layout.z_bits_in_block));
      for (std::uint32_t y = 0U; y < ml.height_elements; ++y) {
        const std::size_t linear_row = static_cast<std::size_t>(z) * depth_pitch +
                                       static_cast<std::size_t>(y) * row_pitch;
        const std::uint32_t block_row = y / block_h;
        const std::uint32_t y_intra = static_cast<std::uint32_t>(
            scatter_bits(y & mask_y, layout.y_masks, layout.y_bits_in_block));
        // The block column advances every block_w texels; keeping it incremental removes a division
        // per texel.
        std::uint32_t block_col = 0U;
        std::uint32_t x_in_block = 0U;
        std::uint64_t block_base =
            slice_base + static_cast<std::uint64_t>(block_row) * tiles_x * block_bytes;
        for (std::uint32_t x = 0U; x < ml.width_elements; ++x) {
          if (x_in_block == block_w) {
            x_in_block = 0U;
            ++block_col;
            block_base += block_bytes;
          }
          const std::uint64_t off = block_base + (x_intra[x_in_block] | y_intra | z_intra);
          if (off + elem_bytes > tiled_len) {
            return LayoutError::BufferTooSmall;
          }
          const std::size_t linear_off = linear_row + static_cast<std::size_t>(x) * elem_bytes;
          if (detile) {
            copy_element(linear_dst + linear_off, tiled_src + off, elem_bytes);
          } else {
            copy_element(tiled_dst + off, linear_src + linear_off, elem_bytes);
          }
          ++x_in_block;
        }
      }
    }
    return LayoutError::None;
  }

  // Generic path: mip tails and any micro-tile larger than the table. Per-element scatter.
  for (std::uint32_t z = 0U; z < depth; ++z) {
    const std::uint32_t sz = first_slice + z;
    for (std::uint32_t y = 0U; y < ml.height_elements; ++y) {
      const std::size_t linear_row = static_cast<std::size_t>(z) * depth_pitch +
                                   static_cast<std::size_t>(y) * row_pitch;
      for (std::uint32_t x = 0U; x < ml.width_elements; ++x) {
        const auto off = layout.element_offset(mip, x, y, sz);
        if (!off.has_value() || *off + elem_bytes > tiled_len) {
          return LayoutError::BufferTooSmall;
        }
        const std::size_t linear_off = linear_row + static_cast<std::size_t>(x) * elem_bytes;
        if (detile) {
          copy_element(linear_dst + linear_off, tiled_src + *off, elem_bytes);
        } else {
          copy_element(tiled_dst + *off, linear_src + linear_off, elem_bytes);
        }
      }
    }
  }
  return LayoutError::None;
}

}  // namespace

LayoutError PlaneLayoutResult::detile(std::span<const std::byte> tiled,
                                      std::uint32_t mip,
                                      std::uint32_t slice,
                                      std::span<std::byte> linear,
                                      std::size_t row_pitch,
                                      std::size_t depth_pitch) const noexcept {
  return copy_subresource(*this, nullptr, tiled.data(), tiled.size(), linear.data(), nullptr,
                          linear.size(), mip, slice, row_pitch, depth_pitch, true);
}

LayoutError PlaneLayoutResult::tile(std::span<std::byte> tiled,
                                    std::uint32_t mip,
                                    std::uint32_t slice,
                                    std::span<const std::byte> linear,
                                    std::size_t row_pitch,
                                    std::size_t depth_pitch) const noexcept {
  return copy_subresource(*this, tiled.data(), nullptr, tiled.size(), nullptr, linear.data(),
                          linear.size(), mip, slice, row_pitch, depth_pitch, false);
}

XboxTextureLayout compute_texture_layout(const TextureDesc& desc) {
  XboxTextureLayout out;
  const auto fmt = lookup_dxgi_format_layout(desc.dxgi_format);
  if (!fmt.has_value() || desc.width == 0U || desc.height == 0U || desc.depth_or_array == 0U) {
    out.error = LayoutError::InvalidDescription;
    return out;
  }
  const std::uint32_t samples = std::max(1U, desc.sample_count);
  if (is_bc_format(desc.dxgi_format) && samples > 1U) {
    out.error = LayoutError::InvalidDescription;
    return out;
  }
  const std::uint32_t d3d = (desc.dimension == TextureDimension::Tex3D) ? desc.depth_or_array : 1U;
  const std::uint32_t max_dim = std::max({desc.width, desc.height, d3d, 1U});
  const std::uint32_t mips = (desc.mip_levels == 0U) ? (32U - static_cast<std::uint32_t>(std::countl_zero(max_dim)))
                                                     : desc.mip_levels;

  PlaneLayoutResult depth_or_color = compute_plane(
      desc.dimension, desc.width, desc.height, desc.depth_or_array, mips,
      fmt->element_bytes, fmt->block_dim, samples, desc.swizzle);
  if (depth_or_color.error != LayoutError::None) {
    out.error = depth_or_color.error;
    return out;
  }
  out.alignment = depth_or_color.alignment_bytes;
  out.planes.push_back(TexturePlane{0ULL, false, std::move(depth_or_color)});

  if (fmt->has_stencil) {
    PlaneLayoutResult stencil = compute_plane(
        desc.dimension, desc.width, desc.height, desc.depth_or_array, mips,
        1U, 1U, samples, desc.swizzle);
    if (stencil.error != LayoutError::None) {
      out.error = stencil.error;
      out.planes.clear();
      return out;
    }
    const std::uint64_t stencil_off = align_up_u64(out.planes[0].layout.size_bytes, stencil.alignment_bytes);
    out.alignment = std::max(out.alignment, stencil.alignment_bytes);
    out.planes.push_back(TexturePlane{stencil_off, true, std::move(stencil)});
  }
  const TexturePlane& last = out.planes.back();
  out.total_size = last.offset + last.layout.size_bytes;
  return out;
}

}  // namespace project6::xbox

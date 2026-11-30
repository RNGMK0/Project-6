#include "project6/xbox_texture_layout.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <string_view>
#include <vector>

namespace {

using namespace project6::xbox;

#define REQUIRE(cond)                                                          \
  do {                                                                         \
    if (!(cond)) {                                                             \
      std::cerr << "FAIL line " << __LINE__ << ": " #cond << "\n";            \
      return false;                                                            \
    }                                                                          \
  } while (false)

std::uint64_t fnv1a_offsets(const PlaneLayoutResult& l) {
  std::uint64_t h = 0xcbf29ce484222325ULL;
  for (std::uint32_t mip = 0; mip < l.mips.size(); ++mip) {
    const auto& m = l.mips[mip];
    const std::uint32_t slices = l.is_3d ? m.depth : l.slices;
    for (std::uint32_t z = 0; z < slices; ++z) {
      for (std::uint32_t y = 0; y < m.height_elements; ++y) {
        for (std::uint32_t x = 0; x < m.width_elements; ++x) {
          const auto off = l.element_offset(mip, x, y, z);
          if (!off.has_value()) {
            return 0ULL;
          }
          const std::uint64_t val = *off;
          for (int b = 0; b < 8; ++b) {
            h = (h ^ ((val >> (b * 8)) & 0xFFULL)) * 0x100000001b3ULL;
          }
        }
      }
    }
  }
  return h;
}

std::uint32_t pick_format_for_bpe(std::uint32_t bpe, bool bc) {
  if (bc) {
    return (bpe == 8U) ? 71U : 98U;  // BC1_UNORM : BC7_UNORM
  }
  switch (bpe) {
    case 1: return 61U;  // R8_UNORM
    case 2: return 49U;  // R8G8_UNORM
    case 4: return 28U;  // R8G8B8A8_UNORM
    case 8: return 10U;  // R16G16B16A16_FLOAT
    case 16: return 2U;  // R32G32B32A32_FLOAT
    default: return 0U;
  }
}

bool test_addrlib_vectors() {
  struct Case {
    SwizzleMode swz;
    TextureDimension dim;
    std::uint32_t bpe;
    bool bc;
    std::uint32_t w;
    std::uint32_t h;
    std::uint32_t d;
    std::uint32_t mips;
    std::uint64_t expected_size;
    std::uint32_t expected_tail_mip;
    std::uint64_t expected_hash;
  };
  static constexpr std::array<Case, 21> kCases = {{
      {SwizzleMode::Sw256BS, TextureDimension::Tex2D, 1, false, 83, 31, 1, 6, 5120ULL, 6U, 0x435e9cad96ffdd81ULL},
      {SwizzleMode::Sw256BD, TextureDimension::Tex2D, 16, true, 109, 71, 1, 6, 13824ULL, 6U, 0xbc2bb84fc5287cb3ULL},
      {SwizzleMode::Sw4KBS, TextureDimension::Tex2D, 8, false, 250, 175, 1, 8, 495616ULL, 4U, 0x1e8772404dcdc56eULL},
      {SwizzleMode::Sw4KBS, TextureDimension::Tex2D, 16, false, 70, 70, 3, 4, 479232ULL, 4U, 0xf9486d1d511cd75cULL},
      {SwizzleMode::Sw4KBD, TextureDimension::Tex2D, 1, false, 33, 17, 1, 6, 8192ULL, 1U, 0xaae10e3f15a1892eULL},
      {SwizzleMode::Sw64KBS, TextureDimension::Tex2D, 2, false, 40, 9, 1, 3, 65536ULL, 0U, 0xf7a37fe641c2d565ULL},
      {SwizzleMode::Sw64KBS, TextureDimension::Tex2D, 4, false, 100, 60, 6, 7, 786432ULL, 1U, 0xe6b750a0b65e09a3ULL},
      {SwizzleMode::Sw64KBS, TextureDimension::Tex2D, 8, false, 65, 33, 1, 7, 131072ULL, 1U, 0xdf0a7ddb9b9341eeULL},
      {SwizzleMode::Sw64KBD, TextureDimension::Tex2D, 16, true, 256, 256, 1, 9, 131072ULL, 1U, 0xe569763003d83e28ULL},
      {SwizzleMode::Sw64KBD, TextureDimension::Tex2D, 4, false, 100, 60, 1, 7, 131072ULL, 1U, 0xb1db1641adaf77a6ULL},
      {SwizzleMode::Sw64KBD, TextureDimension::Tex2D, 1, false, 255, 129, 2, 8, 262144ULL, 1U, 0xd70642f59a015115ULL},
      {SwizzleMode::Linear, TextureDimension::Tex2D, 4, false, 30, 20, 1, 5, 10240ULL, 5U, 0x819a9c1281e640f2ULL},
      {SwizzleMode::Linear, TextureDimension::Tex2D, 2, false, 17, 9, 3, 5, 15360ULL, 5U, 0xbf1a74f17803df62ULL},
      {SwizzleMode::Linear, TextureDimension::Tex1D, 4, false, 1000, 1, 1, 10, 9216ULL, 10U, 0xd37ef9aca5decab4ULL},
      {SwizzleMode::Sw4KBS, TextureDimension::Tex3D, 4, false, 64, 32, 16, 7, 188416ULL, 3U, 0xf06bd42a718390e6ULL},
      {SwizzleMode::Sw4KBS, TextureDimension::Tex3D, 4, false, 4, 4, 16, 5, 8192ULL, 0U, 0xbf87001bad72d375ULL},
      {SwizzleMode::Sw4KBS, TextureDimension::Tex3D, 1, false, 1, 1, 17, 2, 8192ULL, 0U, 0xcdf44ee333e5e03dULL},
      {SwizzleMode::Sw64KBS, TextureDimension::Tex3D, 4, false, 16, 16, 64, 4, 262144ULL, 0U, 0x5d1aa7afc371e8e5ULL},
      {SwizzleMode::Sw64KBS, TextureDimension::Tex3D, 1, false, 8, 8, 128, 4, 262144ULL, 0U, 0x8fecf01065426225ULL},
      {SwizzleMode::Sw64KBS, TextureDimension::Tex3D, 16, false, 33, 17, 40, 6, 1966080ULL, 3U, 0xec9cfd44b89c2fd5ULL},
      {SwizzleMode::Linear, TextureDimension::Tex3D, 4, false, 9, 7, 5, 3, 16640ULL, 3U, 0x6d5b351d4a3d7b5aULL},
  }};
  for (std::size_t idx = 0; idx < kCases.size(); ++idx) {
    const auto& c = kCases[idx];
    TextureDesc d;
    d.dimension = c.dim;
    d.width = c.w;
    d.height = c.h;
    d.depth_or_array = c.d;
    d.mip_levels = c.mips;
    d.dxgi_format = pick_format_for_bpe(c.bpe, c.bc);
    d.swizzle = c.swz;
    const auto tex = compute_texture_layout(d);
    if (tex.error != LayoutError::None || tex.planes.size() != 1U) {
      std::cerr << "FAIL case " << idx << ": layout error\n";
      return false;
    }
    const auto& p = tex.planes[0].layout;
    const std::uint64_t h = fnv1a_offsets(p);
    if (p.size_bytes != c.expected_size || p.first_tail_mip != c.expected_tail_mip || h != c.expected_hash) {
      std::cerr << "FAIL case " << idx << " got (size=" << p.size_bytes
                << ", tail=" << p.first_tail_mip << ", hash=0x" << std::hex << h
                << ") expected (size=" << std::dec << c.expected_size
                << ", tail=" << c.expected_tail_mip << ", hash=0x" << std::hex << c.expected_hash
                << std::dec << ")\n";
      return false;
    }
  }
  return true;
}

bool test_streaming_mip_truncation_and_roundtrip() {
  TextureDesc d;
  d.dimension = TextureDimension::Tex2D;
  d.width = 1024U;
  d.height = 1024U;
  d.mip_levels = 9U;
  d.dxgi_format = 71U;  // BC1_UNORM (8 B per 4x4 block)
  d.swizzle = SwizzleMode::Sw4KBS;
  const auto tex = compute_texture_layout(d);
  REQUIRE(tex.error == LayoutError::None);
  const auto& p = tex.planes[0].layout;
  REQUIRE(p.bytes_from_mip(0U) == p.size_bytes);
  REQUIRE(p.bytes_from_mip(3U) * 4ULL < p.size_bytes);

  std::vector<std::byte> tiled(static_cast<std::size_t>(p.size_bytes));
  for (std::size_t i = 0; i < tiled.size(); ++i) {
    tiled[i] = static_cast<std::byte>((i * 7U) >> 3U);
  }
  for (std::uint32_t mip = 1U; mip < 9U; ++mip) {
    const auto& m = p.mips[mip];
    const std::size_t row_pitch = static_cast<std::size_t>(m.width_elements) * p.element_bytes;
    const std::size_t bytes_needed = row_pitch * m.height_elements;
    std::vector<std::byte> full_out(bytes_needed);
    std::vector<std::byte> trunc_out(bytes_needed);
    REQUIRE(p.detile(tiled, mip, 0U, full_out, row_pitch, bytes_needed) == LayoutError::None);
    const std::size_t resident_len = static_cast<std::size_t>(p.bytes_from_mip(mip));
    REQUIRE(p.detile(std::span<const std::byte>(tiled).first(resident_len), mip, 0U, trunc_out, row_pitch, bytes_needed) ==
            LayoutError::None);
    REQUIRE(full_out == trunc_out);
    REQUIRE(p.detile(std::span<const std::byte>(tiled).first(resident_len - 1U), mip, 0U, trunc_out, row_pitch, bytes_needed) ==
            LayoutError::BufferTooSmall);

    std::vector<std::byte> retiled(tiled.size(), std::byte{0});
    REQUIRE(p.tile(retiled, mip, 0U, trunc_out, row_pitch, bytes_needed) == LayoutError::None);
    std::vector<std::byte> roundtrip(bytes_needed);
    REQUIRE(p.detile(retiled, mip, 0U, roundtrip, row_pitch, bytes_needed) == LayoutError::None);
    REQUIRE(roundtrip == trunc_out);
  }
  return true;
}

bool test_depth_stencil_dual_plane_and_guards() {
  TextureDesc ds;
  ds.width = 1920U;
  ds.height = 1080U;
  ds.dxgi_format = 20U;  // D32_FLOAT_S8X24_UINT
  ds.swizzle = SwizzleMode::Sw64KBZX;
  const auto ds_tex = compute_texture_layout(ds);
  REQUIRE(ds_tex.error == LayoutError::None);
  REQUIRE(ds_tex.planes.size() == 2U);
  REQUIRE(!ds_tex.planes[0].is_stencil);
  REQUIRE(ds_tex.planes[1].is_stencil);
  REQUIRE(ds_tex.planes[0].layout.size_bytes == 1920ULL * 1152ULL * 4ULL);
  REQUIRE(ds_tex.planes[1].offset == ds_tex.planes[0].layout.size_bytes);
  REQUIRE(ds_tex.planes[1].layout.size_bytes == 2048ULL * 1280ULL);
  REQUIRE(!ds_tex.planes[0].layout.addressable);

  // BC multisampled invalid + pitch overflow safety
  TextureDesc bad_bc = ds;
  bad_bc.dxgi_format = 98U;
  bad_bc.sample_count = 4U;
  REQUIRE(compute_texture_layout(bad_bc).error == LayoutError::InvalidDescription);

  TextureDesc vol;
  vol.dimension = TextureDimension::Tex3D;
  vol.width = 4U;
  vol.height = 2U;
  vol.depth_or_array = 2U;
  vol.dxgi_format = 28U;
  vol.swizzle = SwizzleMode::Sw4KBS;
  const auto vol_tex = compute_texture_layout(vol);
  REQUIRE(vol_tex.error == LayoutError::None);
  std::array<std::byte, 72> linear_buf{};
  std::vector<std::byte> tiled_buf(static_cast<std::size_t>(vol_tex.total_size));
  REQUIRE(vol_tex.planes[0].layout.detile(tiled_buf, 0U, 0U, linear_buf,
                                          std::numeric_limits<std::size_t>::max(), 0U) ==
          LayoutError::BufferTooSmall);
  REQUIRE(vol_tex.planes[0].layout.detile(tiled_buf, 0U, 0U, linear_buf, 20U, 16U) ==
          LayoutError::BufferTooSmall);
  return true;
}

// The per-texel element_offset() loop is the previous implementation; the block-table path must
// produce exactly the same bytes for every layout shape.
bool test_block_table_equivalence() {
  std::array<TextureDesc, 4> descs{};
  descs[0].width = 2048U;
  descs[0].height = 2048U;
  descs[0].dxgi_format = 71U;  // BC1
  descs[0].swizzle = SwizzleMode::Sw64KBS;
  descs[1].width = 1024U;
  descs[1].height = 1024U;
  descs[1].dxgi_format = 28U;  // RGBA8
  descs[1].swizzle = SwizzleMode::Sw4KBS;
  descs[2].width = 1280U;
  descs[2].height = 720U;
  descs[2].dxgi_format = 77U;  // BC3
  descs[2].swizzle = SwizzleMode::Sw4KBD;
  descs[3].dimension = TextureDimension::Tex3D;
  descs[3].width = 64U;
  descs[3].height = 64U;
  descs[3].depth_or_array = 16U;
  descs[3].dxgi_format = 28U;
  descs[3].swizzle = SwizzleMode::Sw64KBS;

  for (std::size_t case_index = 0; case_index < descs.size(); ++case_index) {
    const auto& desc = descs[case_index];
    const auto tex = compute_texture_layout(desc);
    REQUIRE(tex.error == LayoutError::None);
    const auto& p = tex.planes[0].layout;
    std::vector<std::byte> tiled(static_cast<std::size_t>(p.size_bytes));
    for (std::size_t i = 0; i < tiled.size(); ++i) {
      tiled[i] = static_cast<std::byte>((i * 31U + (i >> 5U)) & 0xFFU);
    }
    const std::uint32_t mips_to_check = static_cast<std::uint32_t>(p.mips.size());
    for (std::uint32_t mip : {0U, mips_to_check / 2U, mips_to_check - 1U}) {
      const auto& m = p.mips[mip];
      const std::size_t row_pitch = static_cast<std::size_t>(m.width_elements) * p.element_bytes;
      const std::size_t depth_pitch = row_pitch * m.height_elements;
      std::vector<std::byte> fast(static_cast<std::size_t>(m.depth) * depth_pitch);
      std::vector<std::byte> reference(fast.size(), std::byte{0xEE});
      const auto detile_error = p.detile(tiled, mip, 0U, fast, row_pitch, depth_pitch);
      if (detile_error != LayoutError::None) {
        std::cerr << "case " << case_index << " mip " << mip << " detile error "
                  << static_cast<int>(detile_error) << " block " << p.block_width << "x"
                  << p.block_height << "x" << p.block_depth << " texels "
                  << m.width_elements << "x" << m.height_elements << "x" << m.depth << "\n";
      }
      REQUIRE(detile_error == LayoutError::None);
      for (std::uint32_t z = 0U; z < m.depth; ++z) {
        const std::uint32_t sz = p.is_3d ? z : 0U;
        for (std::uint32_t y = 0U; y < m.height_elements; ++y) {
          for (std::uint32_t x = 0U; x < m.width_elements; ++x) {
            const auto off = p.element_offset(mip, x, y, sz);
            REQUIRE(off.has_value());
            std::memcpy(reference.data() + static_cast<std::size_t>(z) * depth_pitch +
                            static_cast<std::size_t>(y) * row_pitch +
                            static_cast<std::size_t>(x) * p.element_bytes,
                        tiled.data() + *off, p.element_bytes);
          }
        }
      }
      REQUIRE(fast == reference);

      // Retiling the same bytes must rebuild the original blocks exactly.
      std::vector<std::byte> retiled(tiled.size(), std::byte{0});
      REQUIRE(p.tile(retiled, mip, 0U, reference, row_pitch, depth_pitch) == LayoutError::None);
      std::vector<std::byte> roundtrip(fast.size());
      REQUIRE(p.detile(retiled, mip, 0U, roundtrip, row_pitch, depth_pitch) == LayoutError::None);
      REQUIRE(roundtrip == reference);
    }
  }
  return true;
}

struct BenchResult {
  double reference_mib_per_second = 0.0;
  double block_table_mib_per_second = 0.0;
  std::uint64_t checksum = 0;
};

BenchResult bench_detile(const TextureDesc& desc, int iterations) {
  const auto tex = compute_texture_layout(desc);
  const auto& p = tex.planes[0].layout;
  const auto& m = p.mips[0];
  const std::size_t row_pitch = static_cast<std::size_t>(m.width_elements) * p.element_bytes;
  const std::size_t depth_pitch = row_pitch * m.height_elements;
  std::vector<std::byte> tiled(static_cast<std::size_t>(p.size_bytes));
  for (std::size_t i = 0; i < tiled.size(); ++i) {
    tiled[i] = static_cast<std::byte>((i * 13U) & 0xFFU);
  }
  std::vector<std::byte> out(static_cast<std::size_t>(m.depth) * depth_pitch);

  BenchResult result;
  const auto bytes = static_cast<double>(out.size()) * static_cast<double>(iterations);

  const auto reference_start = std::chrono::steady_clock::now();
  for (int iter = 0; iter < iterations; ++iter) {
    for (std::uint32_t z = 0U; z < m.depth; ++z) {
      const std::uint32_t sz = p.is_3d ? z : 0U;
      for (std::uint32_t y = 0U; y < m.height_elements; ++y) {
        for (std::uint32_t x = 0U; x < m.width_elements; ++x) {
          const auto off = p.element_offset(0U, x, y, sz);
          std::memcpy(out.data() + static_cast<std::size_t>(z) * depth_pitch +
                          static_cast<std::size_t>(y) * row_pitch +
                          static_cast<std::size_t>(x) * p.element_bytes,
                      tiled.data() + *off, p.element_bytes);
        }
      }
    }
    result.checksum += static_cast<unsigned char>(out[static_cast<std::size_t>(iter) % out.size()]);
  }
  const auto reference_end = std::chrono::steady_clock::now();

  const auto fast_start = std::chrono::steady_clock::now();
  for (int iter = 0; iter < iterations; ++iter) {
    (void)p.detile(tiled, 0U, 0U, out, row_pitch, depth_pitch);
    result.checksum += static_cast<unsigned char>(out[static_cast<std::size_t>(iter) % out.size()]);
  }
  const auto fast_end = std::chrono::steady_clock::now();

  const auto seconds = [](auto from, auto to) {
    return std::chrono::duration<double>(to - from).count();
  };
  result.reference_mib_per_second = bytes / seconds(reference_start, reference_end) / (1024.0 * 1024.0);
  result.block_table_mib_per_second = bytes / seconds(fast_start, fast_end) / (1024.0 * 1024.0);
  return result;
}

int run_benchmarks() {
  std::array<std::pair<const char*, TextureDesc>, 3> cases{};
  cases[0] = {"BC1 2048x2048 64KB_S", TextureDesc{}};
  cases[0].second.width = 2048U;
  cases[0].second.height = 2048U;
  cases[0].second.dxgi_format = 71U;
  cases[0].second.swizzle = SwizzleMode::Sw64KBS;
  cases[1] = {"RGBA8 1024x1024 4KB_S", TextureDesc{}};
  cases[1].second.width = 1024U;
  cases[1].second.height = 1024U;
  cases[1].second.dxgi_format = 28U;
  cases[1].second.swizzle = SwizzleMode::Sw4KBS;
  cases[2] = {"BC3 1280x720 4KB_D", TextureDesc{}};
  cases[2].second.width = 1280U;
  cases[2].second.height = 720U;
  cases[2].second.dxgi_format = 77U;
  cases[2].second.swizzle = SwizzleMode::Sw4KBD;

  for (const auto& [name, desc] : cases) {
    const auto r = bench_detile(desc, 120);
    std::cout << "[bench] " << name << " detile: per-texel " << r.reference_mib_per_second
              << " MiB/s, block-table " << r.block_table_mib_per_second << " MiB/s, speedup "
              << (r.block_table_mib_per_second / r.reference_mib_per_second) << "x (checksum "
              << r.checksum << ")\n";
  }
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  for (int i = 1; i < argc; ++i) {
    if (std::string_view(argv[i]) == "--bench") {
      return run_benchmarks();
    }
    std::cerr << "Unknown option: " << argv[i] << '\n';
    return 2;
  }
  if (!test_addrlib_vectors() || !test_streaming_mip_truncation_and_roundtrip() ||
      !test_depth_stencil_dual_plane_and_guards() || !test_block_table_equivalence()) {
    return 1;
  }
  std::cout << "p6_xbox_texture_layout_test passed (21 addrlib vectors + mip truncation + dual-plane "
               "D/S + block-table equivalence)\n";
  return 0;
}

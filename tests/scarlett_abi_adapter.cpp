#include "project6/scarlett_rhi_adapter.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {

using namespace project6::scarlett_abi;
using project6::rhi::Adapter;
using project6::rhi::Device;
using project6::rhi::TextureFormat;

void require(bool cond, const char* msg) {
  if (!cond) {
    throw std::runtime_error(msg);
  }
}

void put_u16(std::vector<std::byte>& buf, std::size_t off, std::uint16_t v) {
  buf[off + 0] = static_cast<std::byte>(v & 0xFFU);
  buf[off + 1] = static_cast<std::byte>((v >> 8U) & 0xFFU);
}

void put_u32(std::vector<std::byte>& buf, std::size_t off, std::uint32_t v) {
  buf[off + 0] = static_cast<std::byte>(v & 0xFFU);
  buf[off + 1] = static_cast<std::byte>((v >> 8U) & 0xFFU);
  buf[off + 2] = static_cast<std::byte>((v >> 16U) & 0xFFU);
  buf[off + 3] = static_cast<std::byte>((v >> 24U) & 0xFFU);
}

AdapterActivationOptions valid_options() {
  AdapterActivationOptions opt;
  opt.opt_in_enabled = true;
  opt.build_identity.time_date_stamp = ScarlettBuildConstants::kTimeDateStamp;
  opt.build_identity.image_base = ScarlettBuildConstants::kImageBase;
  opt.build_identity.sha256_hex = std::string(ScarlettBuildConstants::kSha256);
  return opt;
}

void test_build_lock_and_address_translation() {
  Device dev(Adapter::Warp);

  // Disabled opt-in must reject.
  AdapterActivationOptions disabled = valid_options();
  disabled.opt_in_enabled = false;
  bool rejected_disabled = false;
  try {
    ScarlettRhiBridge bridge(dev, disabled);
  } catch (const std::runtime_error&) {
    rejected_disabled = true;
  }
  require(rejected_disabled, "Bridge must remain opt-in");

  // Wrong timestamp or SHA must reject.
  AdapterActivationOptions wrong_stamp = valid_options();
  wrong_stamp.build_identity.time_date_stamp = 0x12345678U;
  bool rejected_stamp = false;
  try {
    ScarlettRhiBridge bridge(dev, wrong_stamp);
  } catch (const std::runtime_error&) {
    rejected_stamp = true;
  }
  require(rejected_stamp, "Bridge must reject mismatched timestamp");

  // Format compatibility matrix checks (B5G5R5A1, R9G9B9E5, D+UAV twins).
  const auto b5a1 = map_console_dxgi_format(86U, true, false);
  require(b5a1.host_format == TextureFormat::Rgba8Unorm && b5a1.used_render_target_fallback &&
              b5a1.needs_cpu_format_conversion,
          "B5G5R5A1 RT fallback mapping mismatch");
  const auto r9e5_rt = map_console_dxgi_format(67U, true, false);
  require(r9e5_rt.host_format == TextureFormat::Rgba16Float && r9e5_rt.used_render_target_fallback,
          "R9G9B9E5 RT fallback mapping mismatch");
  const auto ds_uav = map_console_dxgi_format(20U, false, true);
  require(ds_uav.needs_srv_typeless_view && ds_uav.needs_uav_twin_resource,
          "Depth+UAV twin contract mismatch");

  // Pool VA linear translation checks (`0x9E1DAC0..0x9E1DAD0`).
  const GpuLinearPoolRange pool{{0x2000000000ULL}, 0x40000000ULL, {0x8000000000ULL}};
  const auto gpu = pool.translate_cpu_to_gpu({0x2000123400ULL});
  require(gpu.has_value() && gpu->value == 0x8000123400ULL, "CPU->GPU VA translation failed");
  const auto cpu = pool.translate_gpu_to_cpu(*gpu);
  require(cpu.has_value() && cpu->value == 0x2000123400ULL, "GPU->CPU VA reverse translation failed");
  require(!pool.translate_cpu_to_gpu({0x1FFFFFFF00ULL}).has_value(), "Out-of-range low VA accepted");
  require(!pool.translate_cpu_to_gpu({0x2040000000ULL}).has_value(), "Exclusive upper bound VA accepted");
}

void test_bridge_end_to_end(Device& dev) {
  ScarlettRhiBridge bridge(dev, valid_options());
  bridge.set_linear_pool({{0x2000000000ULL}, 0x10000000ULL, {0x9000000000ULL}});

  // 1. Raw grcBuffer (`+0x08`: stride=16, count=4, flags=4 -> 64 bytes).
  std::vector<std::byte> raw_buf(9, std::byte{0});
  put_u32(raw_buf, 0, 16U);
  put_u16(raw_buf, 4, 4U);
  put_u16(raw_buf, 6, 4U);
  raw_buf[8] = std::byte{0x09};
  const GuestCpuAddress buf_cpu{0x2000010000ULL};
  const auto buf_id = bridge.create_buffer_from_raw(raw_buf, buf_cpu);
  require(bridge.find_by_guest_gpu({0x9000010000ULL}) == buf_id, "GPU VA lookup failed for buffer");
  std::vector<std::byte> buf_data(64, std::byte{0x3C});
  bridge.upload_buffer(buf_id, 0, buf_data);
  require(bridge.readback_buffer(buf_id, 0, 64) == buf_data, "Buffer roundtrip through bridge failed");

  // 2. Raw 14-byte grcTexture (`tex+0x38..+0x45`): 64x64 RGBA8 7-mip streaming (`residency=0x10`),
  //    resident from mip 2 (`16x16`), Xbox tiled Sw4KBS detile -> mip-clamped blit -> RT readback!
  std::vector<std::byte> raw_tex(14, std::byte{0});
  put_u16(raw_tex, 0, 64U);
  put_u16(raw_tex, 2, 64U);
  put_u16(raw_tex, 4, 1U);
  raw_tex[6] = std::byte{2};     // 2D
  raw_tex[7] = std::byte{28};    // DXGI_FORMAT_R8G8B8A8_UNORM
  raw_tex[9] = std::byte{0};     // 1x MSAA
  raw_tex[10] = std::byte{7};    // 7 mips
  raw_tex[12] = std::byte{0x10}; // placed streaming

  const auto decoded = decode_grc_texture_desc(raw_tex, project6::xbox::SwizzleMode::Sw4KBS);
  require(decoded.has_value() && decoded->is_placed_streaming(), "Failed decoding raw grcTexture");

  const GuestCpuAddress src_cpu{0x2000020000ULL};
  const auto src_id = bridge.create_texture2d_from_raw(
      raw_tex, src_cpu, project6::xbox::SwizzleMode::Sw4KBS, /*first_resident_mip=*/2U, false);

  std::vector<std::byte> raw_rt(14, std::byte{0});
  put_u16(raw_rt, 0, 16U);
  put_u16(raw_rt, 2, 16U);
  put_u16(raw_rt, 4, 1U);
  raw_rt[6] = std::byte{2};
  raw_rt[7] = std::byte{28};
  raw_rt[10] = std::byte{1};
  const auto rt_id = bridge.create_texture2d_from_raw(
      raw_rt, GuestCpuAddress{0x2000030000ULL}, project6::xbox::SwizzleMode::Linear, 0U, true);

  // Prepare Xbox Sw4KBS memory holding ONLY resident tail starting at mip 2 (16x16 cyan).
  project6::xbox::TextureDesc xb;
  xb.width = 64;
  xb.height = 64;
  xb.mip_levels = 7;
  xb.dxgi_format = 28;
  xb.swizzle = project6::xbox::SwizzleMode::Sw4KBS;
  const auto layout = project6::xbox::compute_texture_layout(xb);
  const auto& plane = layout.planes[0].layout;
  std::vector<std::byte> tiled_vram(static_cast<std::size_t>(plane.size_bytes), std::byte{0});
  std::vector<std::byte> mip2_cyan(16 * 16 * 4);
  for (std::size_t i = 0; i < mip2_cyan.size(); i += 4) {
    mip2_cyan[i + 0] = std::byte{0};
    mip2_cyan[i + 1] = std::byte{255};
    mip2_cyan[i + 2] = std::byte{255};
    mip2_cyan[i + 3] = std::byte{255};
  }
  require(plane.tile(tiled_vram, 2, 0, mip2_cyan, 16 * 4, mip2_cyan.size()) ==
              project6::xbox::LayoutError::None,
          "Failed tiling mip2 cyan");
  const auto resident_span = static_cast<std::size_t>(plane.bytes_from_mip(2));
  bridge.upload_tiled_texture_subresource(
      src_id, *decoded, 2U, std::span<const std::byte>(tiled_vram).first(resident_span));

  // Notice opts.source_mip = 0 gets automatically clamped to first_resident_mip = 2 by bridge!
  bridge.blit_resident(src_id, rt_id);
  const auto rt_out = bridge.readback_texture_mip(rt_id, 0);
  require(rt_out == mip2_cyan, "Bridge resident-clamped blit did not produce exact cyan pixels");

  // 3. Deferred fence retirement keeps resource alive until completed_fence catches up.
  bridge.schedule_retire(src_id, /*completion_fence=*/42ULL);
  require(!bridge.find_by_guest_cpu(src_cpu).has_value(), "Guest lookup should clear on retire request");
  require(bridge.pending_retirement_count() == 1U, "Pending retirement missing");
  require(bridge.retire_completed_fences(41ULL) == 0U && bridge.pending_retirement_count() == 1U,
          "Prematurely destroyed resource before fence completion");
  require(bridge.retire_completed_fences(42ULL) == 1U && bridge.pending_retirement_count() == 0U,
          "Failed retiring resource at fence completion");
  require(!bridge.transfer_log().empty(), "Transfer log missing explicit records");
}

}  // namespace

int main(int argc, char** argv) {
  Adapter adapter = Adapter::Warp;
  bool validate = false;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg == "--hardware") {
      adapter = Adapter::Hardware;
    } else if (arg == "--warp") {
      adapter = Adapter::Warp;
    } else if (arg == "--validate") {
      validate = true;
    } else {
      std::cerr << "Unknown option: " << arg << '\n';
      return 2;
    }
  }
  try {
    if (validate) {
      Device::enable_gpu_validation();
    }
    test_build_lock_and_address_translation();
    Device dev(adapter);
    test_bridge_end_to_end(dev);
    if (validate) {
      dev.check_gpu_validation();
    }
    std::wcout << L"p6_scarlett_abi_test passed on " << dev.adapter_name() << L'\n';
    return 0;
  } catch (const std::exception& err) {
    std::cerr << "p6_scarlett_abi_test failed: " << err.what() << '\n';
    return 1;
  }
}

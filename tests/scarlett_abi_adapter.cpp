#include "project6/scarlett_rhi_adapter.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <thread>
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
  opt.build_identity.image_size = ScarlettBuildConstants::kImageSize;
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

  // Wrong timestamp, image size, or empty/wrong SHA-256 must reject.
  AdapterActivationOptions wrong_stamp = valid_options();
  wrong_stamp.build_identity.time_date_stamp = 0x12345678U;
  bool rejected_stamp = false;
  try {
    ScarlettRhiBridge bridge(dev, wrong_stamp);
  } catch (const std::runtime_error&) {
    rejected_stamp = true;
  }
  require(rejected_stamp, "Bridge must reject mismatched timestamp");

  AdapterActivationOptions empty_sha = valid_options();
  empty_sha.build_identity.sha256_hex.clear();
  bool rejected_empty_sha = false;
  try {
    ScarlettRhiBridge bridge(dev, empty_sha);
  } catch (const std::runtime_error&) {
    rejected_empty_sha = true;
  }
  require(rejected_empty_sha, "Bridge must reject empty SHA-256");

  AdapterActivationOptions wrong_size = valid_options();
  wrong_size.build_identity.image_size = 0x1000U;
  bool rejected_size = false;
  try {
    ScarlettRhiBridge bridge(dev, wrong_size);
  } catch (const std::runtime_error&) {
    rejected_size = true;
  }
  require(rejected_size, "Bridge must reject mismatched image size");

  const auto& info = dev.adapter_info();
  if (info.vendor_id == 0x10DEU && info.device_id == 0x25A2U) {
    require(info.canonical_name == L"NVIDIA GeForce RTX 3050 Laptop GPU", "Canonical PCI name mismatch");
    require(!info.is_uma, "Discrete RTX 3050 must not report UMA");
  }

  // Format compatibility matrix checks (B5G5R5A1, R9G9B9E5, D+UAV twins).
  const auto b5a1 = map_console_dxgi_format(86U, true, false);
  require(b5a1.host_format == TextureFormat::Rgba8Unorm && b5a1.used_render_target_fallback &&
              b5a1.needs_cpu_format_conversion,
          "B5G5R5A1 RT fallback mapping mismatch");
  const auto r9e5_rt = map_console_dxgi_format(67U, true, false);
  require(r9e5_rt.host_format == TextureFormat::Rgba16Float && r9e5_rt.used_render_target_fallback,
          "R9G9B9E5 RT fallback mapping mismatch");
  const auto r9e5_srv = map_console_dxgi_format(67U, false, false);
  require(r9e5_srv.host_format == TextureFormat::R9G9B9E5SharedExp && !r9e5_srv.used_render_target_fallback,
          "R9G9B9E5 sampled mapping mismatch");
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
  const auto& info = dev.adapter_info();
  if (info.vendor_id == 0x10DEU && info.device_id == 0x25A2U) {
    require(info.canonical_name == L"NVIDIA GeForce RTX 3050 Laptop GPU", "Hardware canonical PCI name mismatch");
    require(!info.is_uma, "Discrete RTX 3050 must report !is_uma");
  }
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

  // 4. Scarlett Depth+UAV twin (`+0x45` flags: bit0=depth, bit1=UAV) + clear -> GPU reinterpret sync.
  std::vector<std::byte> raw_ds_uav(14, std::byte{0});
  put_u16(raw_ds_uav, 0, 4U);
  put_u16(raw_ds_uav, 2, 4U);
  put_u16(raw_ds_uav, 4, 1U);
  raw_ds_uav[6] = std::byte{2};
  raw_ds_uav[7] = std::byte{40};   // D32_FLOAT
  raw_ds_uav[10] = std::byte{1};
  raw_ds_uav[13] = std::byte{0x03}; // DSV | UAV
  const auto ds_id = bridge.create_depth_stencil_from_raw(
      raw_ds_uav, GuestCpuAddress{0x2000040000ULL}, GuestCpuAddress{0x2000048000ULL});
  const auto ds_info = bridge.resource_info(ds_id);
  require(ds_info.has_value() && ds_info->depth_uav_twin.has_value(),
          "Depth+UAV twin was not allocated");
  bridge.clear_depth(ds_id, 0.25f);
  bridge.sync_depth_uav_twin(ds_id);
  const auto twin_words = bridge.readback_texture_mip(*ds_info->depth_uav_twin, 0U);
  require(twin_words.size() == 4 * 4 * 4, "Depth UAV twin size mismatch");
  for (std::size_t i = 0; i < twin_words.size(); i += 4) {
    // IEEE-754 float 0.25f == 0x3E800000 LE
    require(twin_words[i + 0] == std::byte{0x00} && twin_words[i + 1] == std::byte{0x00} &&
                twin_words[i + 2] == std::byte{0x80} && twin_words[i + 3] == std::byte{0x3E},
            "Depth->UAV twin reinterpret copy did not preserve 0.25f");
  }

  // 5. Written-as=42 (R32_UINT) -> read-as=67 (R9G9B9E5_SHAREDEXP) bridge path + RT verification.
  std::vector<std::byte> raw_w42(14, std::byte{0});
  put_u16(raw_w42, 0, 4U);
  put_u16(raw_w42, 2, 4U);
  put_u16(raw_w42, 4, 1U);
  raw_w42[6] = std::byte{2};
  raw_w42[7] = std::byte{42};  // DXGI_FORMAT_R32_UINT
  raw_w42[10] = std::byte{1};
  const auto w42_id = bridge.create_texture2d_from_raw(
      raw_w42, GuestCpuAddress{0x2000050000ULL}, project6::xbox::SwizzleMode::Linear, 0U, true);

  std::vector<std::byte> raw_r67(14, std::byte{0});
  put_u16(raw_r67, 0, 4U);
  put_u16(raw_r67, 2, 4U);
  put_u16(raw_r67, 4, 1U);
  raw_r67[6] = std::byte{2};
  raw_r67[7] = std::byte{67};  // DXGI_FORMAT_R9G9B9E5_SHAREDEXP
  raw_r67[10] = std::byte{1};
  const auto r67_id = bridge.create_texture2d_from_raw(
      raw_r67, GuestCpuAddress{0x2000058000ULL}, project6::xbox::SwizzleMode::Linear, 0U, false);

  std::vector<std::byte> e5_words(4 * 4 * 4);
  const std::uint32_t packed_e5 = (16U << 27U) | (64U << 18U) | (128U << 9U) | 256U;
  for (std::size_t i = 0; i < e5_words.size(); i += 4) {
    put_u32(e5_words, i, packed_e5);
  }
  bridge.upload_texture_raw(w42_id, e5_words, 0U);
  bridge.reinterpret_view_copy(w42_id, r67_id);
  std::vector<std::byte> raw_rt4(14, std::byte{0});
  put_u16(raw_rt4, 0, 4U);
  put_u16(raw_rt4, 2, 4U);
  put_u16(raw_rt4, 4, 1U);
  raw_rt4[6] = std::byte{2};
  raw_rt4[7] = std::byte{28};
  raw_rt4[10] = std::byte{1};
  const auto rt4_id = bridge.create_texture2d_from_raw(
      raw_rt4, GuestCpuAddress{0x2000060000ULL}, project6::xbox::SwizzleMode::Linear, 0U, true);
  bridge.blit_resident(r67_id, rt4_id);
  const auto e5_out = bridge.readback_texture_mip(rt4_id, 0U);
  require(e5_out[0] == std::byte{255} &&
              std::to_integer<int>(e5_out[1]) >= 126 && std::to_integer<int>(e5_out[1]) <= 130 &&
              std::to_integer<int>(e5_out[2]) >= 62 && std::to_integer<int>(e5_out[2]) <= 66,
          "Bridge written_as=42 -> read_as=67 reinterpret blit mismatch");

  // 6. Runtime 0xDCE7 shader unpack + DXBC/PRIV inventory caching inside ScarlettRhiBridge.
  // Construct minimal valid 1-part DXBC container containing PRIV (0xDC, 0xE2) inside 0x0003_DCE7.
  const std::array<std::byte, 32 + 4 + 16> dxbc_payload = [] {
    std::array<std::byte, 52> d{};
    d[0] = std::byte{'D'}; d[1] = std::byte{'X'}; d[2] = std::byte{'B'}; d[3] = std::byte{'C'};
    d[20] = std::byte{1};   // major 1
    d[24] = std::byte{52};  // extent
    d[28] = std::byte{1};   // 1 part
    d[32] = std::byte{36};  // part offset
    d[36] = std::byte{'P'}; d[37] = std::byte{'R'}; d[38] = std::byte{'I'}; d[39] = std::byte{'V'};
    d[40] = std::byte{8};   // body size
    d[44] = std::byte{0xDC}; d[45] = std::byte{0xE2}; d[46] = std::byte{2}; d[47] = std::byte{1};
    d[51] = std::byte{1};
    return d;
  }();
  std::vector<std::byte> dce7_shader(12 + dxbc_payload.size(), std::byte{0});
  put_u32(dce7_shader, 0, 0x0003DCE7U);
  put_u32(dce7_shader, 4, static_cast<std::uint32_t>(dce7_shader.size()));
  put_u32(dce7_shader, 8, static_cast<std::uint32_t>(dxbc_payload.size()));
  std::copy(dxbc_payload.begin(), dxbc_payload.end(), dce7_shader.begin() + 12);
  const auto cached_sh = bridge.unpack_and_register_shader(0xCAFE0001ULL, dce7_shader);
  require(cached_sh.inventory.parts.size() == 1U &&
              cached_sh.inventory.parts[0].priv_root_signature.has_value() &&
              cached_sh.inventory.parts[0].priv_root_signature->parameter_count == 2U,
          "Bridge runtime 0xDCE7 shader unpack/inventory failed");
  const auto lookup = bridge.find_cached_shader(0xCAFE0001ULL);
  require(lookup.has_value() && lookup->shader_key == 0xCAFE0001ULL,
          "Bridge shader cache lookup failed");

  // 7. Real D3D12 resource barrier flush + subsequent draw/readback compatibility under GPU validation.
  bridge.transition_resource(r67_id, EngineResourceState::ShaderResource);
  bridge.transition_resource(rt4_id, EngineResourceState::RenderTarget);
  require(bridge.pending_barrier_count() == 2U, "Expected 2 queued resource barriers");
  require(bridge.flush_barriers() == 2U && bridge.pending_barrier_count() == 0U,
          "Real D3D12 barrier flush mismatch");
  bridge.blit_resident(r67_id, rt4_id);
  const auto post_barrier_out = bridge.readback_texture_mip(rt4_id, 0U);
  require(post_barrier_out == e5_out, "Post-barrier blit altered pixel output");

  // 8. Bounded shader LRU cache + bounded transfer ring + concurrent access safety.
  AdapterActivationOptions bounded_opts = valid_options();
  bounded_opts.max_cached_shaders = 2U;
  bounded_opts.max_transfer_log_entries = 4U;
  ScarlettRhiBridge bounded_bridge(dev, bounded_opts);
  bounded_bridge.unpack_and_register_shader(1ULL, dce7_shader);
  bounded_bridge.unpack_and_register_shader(2ULL, dce7_shader);
  require(bounded_bridge.find_cached_shader(1ULL).has_value(), "Key 1 should be MRU");
  bounded_bridge.unpack_and_register_shader(3ULL, dce7_shader);  // Must evict LRU key 2, keeping 1 and 3.
  require(bounded_bridge.shader_cache_size() == 2U &&
              !bounded_bridge.find_cached_shader(2ULL).has_value() &&
              bounded_bridge.find_cached_shader(1ULL).has_value() &&
              bounded_bridge.find_cached_shader(3ULL).has_value(),
          "Bounded shader LRU eviction mismatch");

  std::vector<std::byte> concurrent_raw_buf(9, std::byte{0});
  put_u32(concurrent_raw_buf, 0, 16U);
  concurrent_raw_buf[4] = std::byte{4};
  concurrent_raw_buf[6] = std::byte{4};
  std::vector<std::thread> workers;
  for (int t = 0; t < 4; ++t) {
    workers.emplace_back([&, t] {
      const auto base_va = static_cast<std::uint64_t>(0x3000000000ULL + t * 0x10000ULL);
      const auto id = bounded_bridge.create_buffer_from_raw(concurrent_raw_buf, GuestCpuAddress{base_va});
      std::array<std::byte, 64> payload{};
      payload.fill(static_cast<std::byte>(0x20 + t));
      bounded_bridge.upload_buffer(id, 0U, payload);
      bounded_bridge.transition_resource(id, EngineResourceState::ShaderResource);
      bounded_bridge.flush_barriers();
      const auto rb = bounded_bridge.readback_buffer(id, 0U, 64U);
      require(rb == std::vector<std::byte>(payload.begin(), payload.end()), "Concurrent buffer roundtrip mismatch");
      bounded_bridge.schedule_retire(id, static_cast<std::uint64_t>(t + 1));
    });
  }
  for (auto& w : workers) {
    w.join();
  }
  require(bounded_bridge.retire_completed_fences(4ULL) == 4U && bounded_bridge.pending_retirement_count() == 0U,
          "Concurrent scheduled retirements failed");
  require(bounded_bridge.transfer_log().size() == 4U, "Bounded transfer log cap failed");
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

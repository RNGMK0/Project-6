#include "project6/scarlett_rhi_adapter.hpp"

#include <array>
#include <chrono>
#include <cstddef>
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

template <typename Fn>
void require_throws(const char* msg, Fn&& fn) {
  bool threw = false;
  try {
    fn();
  } catch (const std::exception&) {
    threw = true;
  }
  require(threw, msg);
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

  // RAGE uses a DWORD count and the low 12 bits of a WORD stride.
  std::vector<std::byte> buffer_fields(9, std::byte{0});
  put_u32(buffer_fields, 0, 65537U);
  put_u16(buffer_fields, 4, 0xF003U);
  put_u16(buffer_fields, 6, 4U);
  const auto buffer = decode_grc_buffer_desc(buffer_fields);
  require(buffer.has_value() && buffer->element_count == 65537U && buffer->element_stride == 3U &&
              buffer->backing_bytes == 196611U && buffer->byte_size == 196624U,
          "Buffer count, stride, backing extent or aligned resource width disagrees with the original ABI");
  put_u16(buffer_fields, 6, 0U);
  const auto unaligned = decode_grc_buffer_desc(buffer_fields);
  require(unaligned.has_value() && unaligned->byte_size == unaligned->backing_bytes,
          "Unflagged buffer resource width should equal its backing extent");
  put_u32(buffer_fields, 0, 0xFFFFFFFFU);
  require(!decode_grc_buffer_desc(buffer_fields).has_value(), "An overflowing buffer extent was accepted");
}

void test_bridge_end_to_end(Device& dev) {
  const auto& info = dev.adapter_info();
  if (info.vendor_id == 0x10DEU && info.device_id == 0x25A2U) {
    require(info.canonical_name == L"NVIDIA GeForce RTX 3050 Laptop GPU", "Hardware canonical PCI name mismatch");
    require(!info.is_uma, "Discrete RTX 3050 must report !is_uma");
  }
  ScarlettRhiBridge bridge(dev, valid_options());
  bridge.set_linear_pool({{0x2000000000ULL}, 0x10000000ULL, {0x9000000000ULL}});

  // 1. Raw grcBuffer (`+0x08`: count=16, stride=4, flags=4 -> 64 bytes).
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
  const auto replacement_id = bridge.create_buffer_from_raw(raw_buf, buf_cpu);
  bridge.schedule_retire(buf_id, 1U);
  require(bridge.find_by_guest_cpu(buf_cpu) == replacement_id &&
              bridge.find_by_guest_gpu({0x9000010000ULL}) == replacement_id,
          "Retiring the old buffer erased a newer address registration");
  require(bridge.retire_completed_fences(1U) == 1U && bridge.resource_info(replacement_id).has_value(),
          "Completing retirement affected the replacement buffer");
  bridge.schedule_retire(replacement_id, 2U);
  require(!bridge.find_by_guest_cpu(buf_cpu) && !bridge.find_by_guest_gpu({0x9000010000ULL}) &&
              bridge.retire_completed_fences(2U) == 1U,
          "Retiring the current address registration must unlink it");

  const ObservedBufferBinding observed{0xCAFEU, 0xBABEU, buf_cpu, {0x12340000ULL}};
  const auto paired = bridge.create_observed_buffer(observed, buf_data);
  require(paired.has_value() && bridge.find_observed_buffer(observed.object) == paired &&
              bridge.find_by_guest_cpu(observed.backing) == paired &&
              bridge.find_by_guest_gpu(observed.gpu_address) == paired &&
              !bridge.find_by_guest_gpu({0x9000010000ULL}),
          "Observed buffer registration did not use the captured addresses");
  require(bridge.readback_buffer(*paired, 0, buf_data.size()) == buf_data,
          "Observed buffer payload did not reach the native resource");
  require(!bridge.create_observed_buffer(observed, buf_data) &&
              !bridge.create_observed_buffer({1U, 2U, observed.backing, {3U}}, buf_data) &&
              !bridge.create_observed_buffer({1U, 2U, {3U}, observed.gpu_address}, buf_data),
          "An observed resource overwrote an active lifetime or address");
  require(!bridge.retire_observed_buffer(*paired, observed.object, 3U, observed.backing, 4U) &&
              bridge.retire_observed_buffer(*paired, observed.object, observed.original_resource, observed.backing, 4U) &&
              !bridge.find_observed_buffer(observed.object) && bridge.retire_completed_fences(3U) == 0U,
          "Observed buffer retirement ignored provenance or its fence gate");
  const auto reused = bridge.create_observed_buffer(observed, buf_data);
  require(reused.has_value() && reused != paired &&
              !bridge.retire_observed_buffer(*paired, observed.object, observed.original_resource, observed.backing, 4U) &&
              bridge.retire_completed_fences(4U) == 1U && bridge.find_observed_buffer(observed.object) == reused,
          "An older retirement affected the reused observed buffer lifetime");
  require(bridge.retire_observed_buffer(*reused, observed.object, observed.original_resource, observed.backing, 5U) &&
              bridge.retire_completed_fences(5U) == 1U,
          "Could not retire the current observed buffer lifetime");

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

void test_xmem_uma_adaptation(Adapter adapter, bool validate) {
  constexpr std::size_t kPage = static_cast<std::size_t>(XmemPageGeometry::kPhysicalPageBytes);
  constexpr std::uint64_t kReservedPages = 24U;  // 1.5 MiB of guest VA.
  constexpr std::uint64_t kVramBudget = 4ULL * 1024ULL * 1024ULL * 1024ULL;

  project6::rhi::DeviceOptions options;
  options.staging_ring_bytes = 256U * 1024U;  // Small ring so writes must wrap and reuse slices.
  options.heap_chunk_bytes = 1024U * 1024U;
  options.enable_heap_suballocation = true;
  options.budget_override_bytes = kVramBudget;
  Device dev(adapter, options);
  ScarlettRhiBridge bridge(dev, valid_options());

  // 1. Virtual reservation: 4 KiB granularity, explicit page-aligned base, overlaps rejected.
  const GuestCpuAddress reserve{0x3000000000ULL};
  const auto reserved = bridge.xmem_virtual_alloc(reserve, kReservedPages * kPage);
  require(reserved.value == reserve.value, "XMemVirtualAlloc did not return the reserved base");
  require_throws("XMemVirtualAlloc accepted an overlapping reservation", [&] {
    (void)bridge.xmem_virtual_alloc(GuestCpuAddress{reserve.value + kPage}, kPage);
  });
  require_throws("XMemVirtualAlloc accepted a page-unaligned base", [&] {
    (void)bridge.xmem_virtual_alloc(GuestCpuAddress{reserve.value + 0x100000000ULL + 0x800ULL}, kPage);
  });
  require_throws("XMemVirtualAlloc accepted a null base without a guest allocator", [&] {
    (void)bridge.xmem_virtual_alloc(GuestCpuAddress{0}, kPage);
  });

  // 2. Physical pages become real placed resources inside suballocated heap chunks.
  const auto before_pools = dev.memory_stats();
  const auto pool_a = bridge.xmem_allocate_physical_pages(2U * kPage);   // 128 KiB
  const auto pool_b = bridge.xmem_allocate_physical_pages(16U * kPage);  // 1 MiB
  const auto after_pools = dev.memory_stats();
  require(after_pools.placed_resource_count == before_pools.placed_resource_count + 2U,
          "XMem physical pages must be placed suballocated resources");
  require(after_pools.heap_allocated_bytes == before_pools.heap_allocated_bytes + 18U * kPage,
          "XMem physical pages did not consume suballocated heap bytes");
  require(after_pools.heap_chunk_count == before_pools.heap_chunk_count + 2U,
          "XMem physical pages were expected to span two heap chunks");

  // 3. Mapping, zero-fill semantics, and staged writes across page and mapping boundaries.
  const GuestCpuAddress map_a{reserve.value};
  const GuestCpuAddress map_b{reserve.value + 2U * kPage};
  bridge.xmem_map_physical_pages(map_a, pool_a, 0ULL, 2U * kPage);
  bridge.xmem_map_physical_pages(map_b, pool_b, 0ULL, 16U * kPage);
  require(bridge.xmem_read_mapped(map_a, 2U * kPage) == std::vector<std::byte>(2U * kPage, std::byte{0}),
          "XMemAllocatePhysicalPages must zero-fill newly committed pages");
  require_throws("XMemMapPhysicalPages accepted an overlapping mapping", [&] {
    bridge.xmem_map_physical_pages(map_a, pool_b, 0ULL, kPage);
  });
  require_throws("XMemMapPhysicalPages accepted a page-unaligned length", [&] {
    bridge.xmem_map_physical_pages(GuestCpuAddress{reserve.value + 20U * kPage}, pool_b, 0ULL, 0x800ULL);
  });
  require_throws("XMemMapPhysicalPages accepted a destination outside the reservation", [&] {
    bridge.xmem_map_physical_pages(GuestCpuAddress{reserve.value + kReservedPages * kPage}, pool_b, 0ULL, kPage);
  });
  require_throws("XMemMapPhysicalPages accepted a range beyond the committed pool", [&] {
    bridge.xmem_map_physical_pages(GuestCpuAddress{reserve.value + 20U * kPage}, pool_a, 0ULL, 4U * kPage);
  });

  std::vector<std::byte> payload_a(2U * kPage);
  for (std::size_t i = 0; i < payload_a.size(); ++i) {
    payload_a[i] = static_cast<std::byte>((i * 7U) & 0xFFU);
  }
  std::vector<std::byte> payload_b(16U * kPage);
  for (std::size_t i = 0; i < payload_b.size(); ++i) {
    payload_b[i] = static_cast<std::byte>(0xA5U ^ (i & 0xFFU));
  }
  bridge.xmem_write_mapped(map_a, payload_a);
  bridge.xmem_write_mapped(map_b, payload_b);
  require(bridge.xmem_read_mapped(map_a, payload_a.size()) == payload_a,
          "Mapped guest write/read round-trip mismatch for the small pool");
  require(bridge.xmem_read_mapped(GuestCpuAddress{map_b.value + kPage}, kPage) ==
              std::vector<std::byte>(payload_b.begin() + static_cast<std::ptrdiff_t>(kPage),
                                     payload_b.begin() + static_cast<std::ptrdiff_t>(2U * kPage)),
          "Mapped guest read at a page offset mismatch for the large pool");

  // One guest write spanning the tail of pool A and the head of pool B must split by mapping.
  const GuestCpuAddress cross_base{map_b.value - kPage};
  std::vector<std::byte> cross(3U * kPage, std::byte{0x11});
  bridge.xmem_write_mapped(cross_base, cross);
  require(bridge.xmem_read_mapped(cross_base, cross.size()) == cross,
          "Cross-mapping guest write was not routed per mapped range");
  // The cross write replaced pool B's first two pages, so that is its expected content from here on.
  std::vector<std::byte> expected_b = payload_b;
  std::fill(expected_b.begin(), expected_b.begin() + static_cast<std::ptrdiff_t>(2U * kPage), std::byte{0x11});
  require_throws("Mapped write to an unmapped guest range succeeded", [&] {
    bridge.xmem_write_mapped(GuestCpuAddress{reserve.value + 20U * kPage},
                             std::vector<std::byte>(16U, std::byte{0}));
  });

  // 4. Working-set statistics are live native counters in bytes and 64 KiB pages.
  const auto staged = bridge.xmem_working_set_statistics();
  require(staged.reserved_virtual_bytes == kReservedPages * kPage, "Working set reserved VA mismatch");
  require(staged.committed_virtual_bytes == 18U * kPage && staged.mapped_range_count == 2U,
          "Working set committed VA/mapping count mismatch");
  require(staged.physical_bytes == 18U * kPage && staged.physical_page_count == 18U && staged.pool_count == 2U,
          "Working set physical page accounting mismatch");
  require(staged.budget_bytes == kVramBudget, "Working set did not report the 4 GB budget profile");
  require(staged.staging_ring_bytes == 256U * 1024U, "Working set must report the real staging ring capacity");
  require(staged.staging_fallback_allocations == 0ULL,
          "XMem staging path fell back to per-allocation committed buffers");
  require(staged.copy_queue_submissions >= 12ULL, "XMem staging path did not use the dedicated COPY queue");
  require(staged.staging_used_bytes <= staged.staging_ring_bytes, "Working set staging usage exceeds capacity");
  require(staged.staged_upload_bytes == 39U * kPage, "Working set staged byte accounting mismatch");

  // 5. Page locks pin their heap; budget trim evicts only the cold pool, which promotes on reuse.
  bridge.xmem_lock_pages(map_a, 2U * kPage);
  const auto locked = bridge.xmem_working_set_statistics();
  require(locked.locked_bytes == 2U * kPage && locked.locked_page_count == 2U,
          "XMem page-lock accounting mismatch");

  dev.advance_frame();
  dev.advance_frame();
  const auto evicted = bridge.xmem_trim_to_budget(1024U * 1024U);
  require(evicted >= 1U, "Budget trim did not evict the cold XMem heap chunk");
  const auto pressured = bridge.xmem_working_set_statistics();
  require(pressured.eviction_count >= 1ULL, "Budget trim did not record an eviction");
  require(pressured.resident_physical_bytes == 2U * kPage && pressured.resident_page_count == 2U,
          "Locked XMem pages must stay resident under budget pressure");
  require(pressured.evicted_physical_bytes == 16U * kPage && pressured.evicted_page_count == 16U,
          "Cold XMem physical pages were not evicted under a 1 MiB budget target");

  require(bridge.xmem_read_mapped(map_b, expected_b.size()) == expected_b,
          "Re-promoted mapped pages lost their contents");
  const auto promoted = bridge.xmem_working_set_statistics();
  require(promoted.evicted_physical_bytes == 0ULL && promoted.promotion_count >= 1ULL,
          "Evicted XMem pages must promote through MakeResident on access");

  bridge.xmem_unlock_pages(map_a, 2U * kPage);
  require(bridge.xmem_working_set_statistics().locked_bytes == 0ULL, "Unlock did not clear the page lock");
  bridge.xmem_flush_pages(map_a, 2U * kPage);
  require(bridge.xmem_working_set_statistics().flush_count == 1ULL, "XMem flush accounting mismatch");
  require_throws("XMem flush of an unmapped range succeeded", [&] {
    bridge.xmem_flush_pages(GuestCpuAddress{reserve.value + 20U * kPage}, kPage);
  });

  // 6. Teardown returns every suballocated block and reservation; unsafe frees are rejected.
  require_throws("Freeing a mapped physical page pool succeeded", [&] { bridge.xmem_free_physical_pages(pool_b); });
  require_throws("Virtual free with live mappings succeeded", [&] { bridge.xmem_virtual_free(reserve); });
  require_throws("Unmapping a range that was never mapped succeeded", [&] {
    bridge.xmem_unmap_physical_pages(GuestCpuAddress{reserve.value + 20U * kPage}, kPage);
  });

  const auto before_release = dev.memory_stats();
  bridge.xmem_unmap_physical_pages(map_b, 16U * kPage);
  bridge.xmem_unmap_physical_pages(map_a, 2U * kPage);
  bridge.xmem_free_physical_pages(pool_b);
  bridge.xmem_free_physical_pages(pool_a);
  const auto released = dev.memory_stats();
  require(released.heap_allocated_bytes + 18U * kPage == before_release.heap_allocated_bytes,
          "Freed XMem pools did not return their suballocated heap blocks");
  require(released.placed_resource_count + 2U == before_release.placed_resource_count,
          "Freed XMem pools left live placed allocations");

  bridge.xmem_virtual_free(reserve);
  const auto final_stats = bridge.xmem_working_set_statistics();
  require(final_stats.pool_count == 0U && final_stats.mapped_range_count == 0U &&
              final_stats.reserved_virtual_bytes == 0ULL && final_stats.physical_bytes == 0ULL,
          "XMem teardown did not release every native reservation and page");
  require_throws("Double free of a physical page pool succeeded", [&] { bridge.xmem_free_physical_pages(pool_a); });

  if (validate) {
    dev.check_gpu_validation();
  }
}

/// G1/G2/G3: scatter mapping, the devkit tools working set and the CRT-style allocation arena all
/// run on the same page table, bounded staging ring and placed-heap suballocator.
void test_xmem_scatter_tools_and_crt(Adapter adapter, bool validate) {
  constexpr std::size_t kPage = static_cast<std::size_t>(XmemPageGeometry::kPhysicalPageBytes);
  constexpr std::uint64_t kArenaBase = 0x5000000000ULL;
  constexpr std::uint64_t kArenaSpan = 4ULL * 1024ULL * 1024ULL;
  constexpr std::uint64_t kToolsBytes = 1024ULL * 1024ULL;

  project6::rhi::DeviceOptions options;
  options.staging_ring_bytes = 128U * 1024U;
  options.heap_chunk_bytes = 1024U * 1024U;
  options.enable_heap_suballocation = true;
  options.budget_override_bytes = 2ULL * 1024ULL * 1024ULL * 1024ULL;
  Device dev(adapter, options);

  // Unconfigured gaps keep signalling deterministically instead of inventing capacity.
  ScarlettRhiBridge retail(dev, valid_options());
  require(!retail.xmem_tools_memory_available(), "Tools memory must report unavailable by default");
  require(retail.xmem_tools_working_set_bytes() == 0ULL, "Default tools working set must be zero bytes");
  require_throws("XMemTransferMemory succeeded without a tools working set", [&] {
    retail.xmem_transfer_tools_memory(GuestCpuAddress{kArenaBase}, 64U);
  });
  require_throws("A devkit tools write succeeded without a tools working set", [&] {
    const std::array<std::byte, 8> probe{};
    retail.xmem_fill_tools_memory(probe);
  });
  require_throws("XMemAlloc succeeded without a configured guest arena", [&] { (void)retail.xmem_alloc(4096ULL); });
  require_throws("XMemVirtualAlloc with a null base succeeded without a guest arena", [&] {
    (void)retail.xmem_virtual_alloc(GuestCpuAddress{0}, kPage);
  });

  AdapterActivationOptions configured = valid_options();
  configured.xmem_arena_base = kArenaBase;
  configured.xmem_arena_span = kArenaSpan;
  configured.xmem_tools_working_set_bytes = kToolsBytes;
  ScarlettRhiBridge bridge(dev, configured);
  require(bridge.xmem_tools_memory_available(), "Configured tools working set must report available");
  require(bridge.xmem_tools_working_set_bytes() == kToolsBytes, "Tools working set size mismatch");

  // ---- G1: scatter tiles committed runs from three pools into one reserved guest range.
  const auto scatter = bridge.xmem_virtual_alloc(GuestCpuAddress{0}, 8U * kPage);
  const auto pool_a = bridge.xmem_allocate_physical_pages(2U * kPage);
  const auto pool_b = bridge.xmem_allocate_physical_pages(4U * kPage);
  const auto pool_c = bridge.xmem_allocate_physical_pages(2U * kPage);

  std::vector<std::byte> tile_head(2U * kPage);
  std::vector<std::byte> tile_mid(2U * kPage);
  std::vector<std::byte> tile_tail(2U * kPage);
  for (std::size_t i = 0; i < tile_head.size(); ++i) {
    tile_head[i] = static_cast<std::byte>((i * 3U) & 0xFFU);
    tile_mid[i] = static_cast<std::byte>((i * 5U + 0x40U) & 0xFFU);
    tile_tail[i] = static_cast<std::byte>((i * 11U + 0x80U) & 0xFFU);
  }

  const std::array<XmemScatterRange, 3> tiles{{
      XmemScatterRange{pool_a, 0ULL, 2U * kPage},
      XmemScatterRange{pool_b, kPage, 2U * kPage},  // non-zero pool offset must tile, not copy
      XmemScatterRange{pool_c, 0ULL, 2U * kPage},
  }};
  bridge.xmem_map_physical_pages_scatter(scatter, tiles);
  const auto scattered = bridge.xmem_working_set_statistics();
  require(scattered.committed_virtual_bytes == 6U * kPage && scattered.mapped_range_count == 3U,
          "Scatter mapping must add one page-table entry per committed run");
  require_throws("Scatter accepted an empty range list", [&] {
    bridge.xmem_map_physical_pages_scatter(GuestCpuAddress{scatter.value + 6U * kPage},
                                           std::span<const XmemScatterRange>());
  });
  require_throws("Scatter accepted a page-unaligned destination", [&] {
    const std::array<XmemScatterRange, 1> run{{XmemScatterRange{pool_a, 0ULL, kPage}}};
    bridge.xmem_map_physical_pages_scatter(GuestCpuAddress{scatter.value + 0x800ULL}, run);
  });
  require_throws("Scatter accepted a sub-page run length", [&] {
    const std::array<XmemScatterRange, 1> run{{XmemScatterRange{pool_a, 0ULL, 0x800ULL}}};
    bridge.xmem_map_physical_pages_scatter(GuestCpuAddress{scatter.value + 6U * kPage}, run);
  });
  require_throws("Scatter accepted an unknown pool", [&] {
    const std::array<XmemScatterRange, 1> run{{XmemScatterRange{0xFFFFU, 0ULL, kPage}}};
    bridge.xmem_map_physical_pages_scatter(GuestCpuAddress{scatter.value + 6U * kPage}, run);
  });
  require_throws("Scatter accepted a run beyond the committed pool", [&] {
    const std::array<XmemScatterRange, 1> run{{XmemScatterRange{pool_a, 0ULL, 4U * kPage}}};
    bridge.xmem_map_physical_pages_scatter(GuestCpuAddress{scatter.value + 6U * kPage}, run);
  });
  require_throws("Scatter accepted a destination outside the reservation", [&] {
    const std::array<XmemScatterRange, 1> run{{XmemScatterRange{pool_a, 0ULL, kPage}}};
    bridge.xmem_map_physical_pages_scatter(GuestCpuAddress{scatter.value + 8U * kPage}, run);
  });
  require_throws("Scatter overlapped an existing mapping", [&] {
    const std::array<XmemScatterRange, 1> run{{XmemScatterRange{pool_a, 0ULL, kPage}}};
    bridge.xmem_map_physical_pages_scatter(scatter, run);
  });
  require(bridge.xmem_working_set_statistics().mapped_range_count == 3U,
          "A rejected scatter mutated the page table");

  bridge.xmem_write_mapped(scatter, tile_head);
  bridge.xmem_write_mapped(GuestCpuAddress{scatter.value + 2U * kPage}, tile_mid);
  bridge.xmem_write_mapped(GuestCpuAddress{scatter.value + 4U * kPage}, tile_tail);
  std::vector<std::byte> expected_scatter;
  expected_scatter.insert(expected_scatter.end(), tile_head.begin(), tile_head.end());
  expected_scatter.insert(expected_scatter.end(), tile_mid.begin(), tile_mid.end());
  expected_scatter.insert(expected_scatter.end(), tile_tail.begin(), tile_tail.end());
  require(bridge.xmem_read_mapped(scatter, expected_scatter.size()) == expected_scatter,
          "Scatter write/read round-trip mismatch");

  // Routing proof: pool B alone must hold the tile written into its offset.
  bridge.xmem_unmap_physical_pages(scatter, 6U * kPage);
  bridge.xmem_map_physical_pages(scatter, pool_b, kPage, 2U * kPage);
  require(bridge.xmem_read_mapped(scatter, 2U * kPage) == tile_mid,
          "Scatter did not route the second run into its pool offset");
  bridge.xmem_unmap_physical_pages(scatter, 2U * kPage);

  // ---- G2: the devkit tools working set moves through the same bounded staging ring.
  std::vector<std::byte> tool_block(kPage);
  for (std::size_t i = 0; i < tool_block.size(); ++i) {
    tool_block[i] = static_cast<std::byte>((i ^ 0x5AU) & 0xFFU);
  }
  bridge.xmem_fill_tools_memory(tool_block);
  bridge.xmem_map_physical_pages(scatter, pool_a, 0ULL, 2U * kPage);
  bridge.xmem_transfer_tools_memory(scatter, kPage);
  require(bridge.xmem_read_mapped(scatter, kPage) == tool_block,
          "XMemTransferMemory did not stage the tools block into guest pages");
  const auto tools_stats = bridge.xmem_working_set_statistics();
  require(tools_stats.tools_available && tools_stats.tools_working_set_bytes == kToolsBytes,
          "Working set statistics did not report the configured tools buffer");
  require(tools_stats.tools_transferred_bytes == kPage, "Tools transferred byte accounting mismatch");
  require(tools_stats.staging_fallback_allocations == 0ULL,
          "Tools transfer fell back to a per-allocation committed staging buffer");
  require_throws("XMemTransferMemory exceeded the verified 16 MiB tools block", [&] {
    bridge.xmem_transfer_tools_memory(scatter, 16ULL * 1024ULL * 1024ULL + kPage);
  });
  require_throws("XMemTransferMemory exceeded the configured tools working set", [&] {
    bridge.xmem_transfer_tools_memory(scatter, 2ULL * kToolsBytes);
  });
  bridge.xmem_unmap_physical_pages(scatter, 2U * kPage);
  require_throws("XMemTransferMemory wrote into an unmapped guest range", [&] {
    bridge.xmem_transfer_tools_memory(scatter, kPage);
  });
  require_throws("XMemFree accepted a non-crt guest range", [&] { bridge.xmem_free(scatter); });

  // ---- G3: CRT-style allocations reserve arena VA, commit a pool and map it like any guest range.
  const auto heap_before_crt = dev.memory_stats();
  const auto crt = bridge.xmem_alloc(100000ULL, 4096ULL);
  require((crt.value % static_cast<std::uint64_t>(kPage)) == 0ULL,
          "XMemAlloc must return a 64 KiB page-aligned guest address");
  require(crt.value >= kArenaBase && crt.value + 2ULL * kPage <= kArenaBase + kArenaSpan,
          "XMemAlloc returned an address outside the configured arena");
  require(bridge.xmem_read_mapped(crt, 100000U) == std::vector<std::byte>(100000U, std::byte{0}),
          "XMemAlloc must zero-fill its committed pages");
  std::vector<std::byte> crt_payload(4096U, std::byte{0x7E});
  bridge.xmem_write_mapped(crt, crt_payload);
  require(bridge.xmem_read_mapped(crt, crt_payload.size()) == crt_payload,
          "XMemAlloc allocation is not addressed through the page table");
  const auto crt_stats = bridge.xmem_working_set_statistics();
  require(crt_stats.crt_allocation_count == 1U && crt_stats.crt_allocated_bytes == 100000ULL,
          "XMemAlloc statistics mismatch");
  require(dev.memory_stats().heap_allocated_bytes == heap_before_crt.heap_allocated_bytes + 2U * kPage,
          "XMemAlloc did not commit exactly two 64 KiB pages through the suballocator");

  const auto wide = bridge.xmem_alloc(kPage, 2ULL * 1024ULL * 1024ULL);
  require((wide.value % (2ULL * 1024ULL * 1024ULL)) == 0ULL,
          "XMemAlloc did not honour a 2 MiB alignment request");
  require_throws("XMemAlloc accepted a non-power-of-two alignment", [&] {
    (void)bridge.xmem_alloc(kPage, 3ULL * kPage);
  });

  bridge.xmem_free(wide);
  bridge.xmem_free(crt);
  const auto after_crt = bridge.xmem_working_set_statistics();
  require(after_crt.crt_allocation_count == 0U && after_crt.crt_allocated_bytes == 0ULL,
          "XMemFree did not release the CRT allocation accounting");
  require(dev.memory_stats().heap_allocated_bytes == heap_before_crt.heap_allocated_bytes,
          "XMemFree did not return the suballocated heap block");
  require_throws("Double free of an XMemAlloc address succeeded", [&] { bridge.xmem_free(crt); });

  // The arena must hand the exact released range back, proving VA reuse rather than growth.
  const auto reused = bridge.xmem_alloc(100000ULL, 4096ULL);
  require(reused.value == crt.value, "XMemAlloc did not reuse the released arena range");
  bridge.xmem_free(reused);

  bridge.xmem_free_physical_pages(pool_c);
  bridge.xmem_free_physical_pages(pool_b);
  bridge.xmem_free_physical_pages(pool_a);
  bridge.xmem_virtual_free(scatter);
  require(bridge.xmem_working_set_statistics().reserved_virtual_bytes == 0ULL,
          "G1-G3 teardown left guest reservations behind");

  if (validate) {
    dev.check_gpu_validation();
  }
}

/// Opt-in measurement of the adapted XMem staging path (not part of CTest): streams a fixed
/// 16 MiB guest range through mapped physical pages and reports wall time and fallbacks.
void run_xmem_throughput(Adapter adapter) {
  constexpr std::size_t kChunk = 1024U * 1024U;
  constexpr std::size_t kTotal = 16U * kChunk;
  Device dev(adapter);
  ScarlettRhiBridge bridge(dev, valid_options());
  const GuestCpuAddress base{0x3100000000ULL};
  const auto reserved = bridge.xmem_virtual_alloc(base, kTotal);
  require(reserved.value == base.value, "Throughput reservation mismatch");
  const auto pool = bridge.xmem_allocate_physical_pages(kTotal);
  bridge.xmem_map_physical_pages(base, pool, 0ULL, kTotal);

  std::vector<std::byte> chunk(kChunk);
  for (std::size_t i = 0; i < chunk.size(); ++i) {
    chunk[i] = static_cast<std::byte>(i & 0xFFU);
  }
  const auto start = std::chrono::steady_clock::now();
  for (std::size_t offset = 0; offset < kTotal; offset += kChunk) {
    bridge.xmem_write_mapped(GuestCpuAddress{base.value + offset}, chunk);
  }
  bridge.xmem_flush_pages(base, kTotal);
  const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
  const auto stats = bridge.xmem_working_set_statistics();
  const auto tail = bridge.xmem_read_mapped(GuestCpuAddress{base.value + kTotal - kChunk}, kChunk);
  require(tail == chunk, "XMem throughput write verification failed");
  const double seconds = elapsed > 0.0 ? elapsed : 1e-9;
  std::wcout << L"XMem staged " << kTotal / kChunk << L" MiB through a " << stats.staging_ring_bytes / 1024U
             << L" KiB ring in " << elapsed * 1000.0 << L" ms (" << (static_cast<double>(kTotal) / kChunk) / seconds
             << L" MiB/s), staged_bytes=" << stats.staged_upload_bytes
             << L", fallbacks=" << stats.staging_fallback_allocations
             << L", budget=" << stats.budget_bytes << L" bytes\n";

  bridge.xmem_unmap_physical_pages(base, kTotal);
  bridge.xmem_free_physical_pages(pool);
  bridge.xmem_virtual_free(base);
}

}  // namespace

int main(int argc, char** argv) {
  Adapter adapter = Adapter::Warp;
  bool validate = false;
  bool throughput = false;
  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg == "--hardware") {
      adapter = Adapter::Hardware;
    } else if (arg == "--warp") {
      adapter = Adapter::Warp;
    } else if (arg == "--validate") {
      validate = true;
    } else if (arg == "--xmem-throughput") {
      throughput = true;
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
    test_xmem_uma_adaptation(adapter, validate);
    test_xmem_scatter_tools_and_crt(adapter, validate);
    if (throughput) {
      run_xmem_throughput(adapter);
    }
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

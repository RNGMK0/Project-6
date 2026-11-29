#include "project6/scarlett_rhi_adapter.hpp"

#include <algorithm>
#include <cctype>
#include <stdexcept>
#include <utility>

namespace project6::scarlett_abi {

namespace {

constexpr std::uint16_t read_u16(std::span<const std::byte> b, std::size_t off) noexcept {
  return static_cast<std::uint16_t>(std::to_integer<std::uint16_t>(b[off]) |
                                    (std::to_integer<std::uint16_t>(b[off + 1]) << 8U));
}

constexpr std::uint32_t read_u32(std::span<const std::byte> b, std::size_t off) noexcept {
  return static_cast<std::uint32_t>(std::to_integer<std::uint32_t>(b[off]) |
                                    (std::to_integer<std::uint32_t>(b[off + 1]) << 8U) |
                                    (std::to_integer<std::uint32_t>(b[off + 2]) << 16U) |
                                    (std::to_integer<std::uint32_t>(b[off + 3]) << 24U));
}

bool ascii_iequals(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (std::toupper(static_cast<unsigned char>(a[i])) !=
        std::toupper(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

project6::rhi::ResourceState to_rhi_state(EngineResourceState state) noexcept {
  switch (state) {
    case EngineResourceState::Common: return project6::rhi::ResourceState::Common;
    case EngineResourceState::CopyDest: return project6::rhi::ResourceState::CopyDest;
    case EngineResourceState::CopySource: return project6::rhi::ResourceState::CopySource;
    case EngineResourceState::ShaderResource: return project6::rhi::ResourceState::ShaderResource;
    case EngineResourceState::RenderTarget: return project6::rhi::ResourceState::RenderTarget;
    case EngineResourceState::UnorderedAccess: return project6::rhi::ResourceState::UnorderedAccess;
    case EngineResourceState::DepthWrite: return project6::rhi::ResourceState::DepthWrite;
  }
  return project6::rhi::ResourceState::Common;
}

}  // namespace

bool verify_build_identity(const BuildIdentityProbe& probe) noexcept {
  if (probe.time_date_stamp != ScarlettBuildConstants::kTimeDateStamp ||
      probe.image_base != ScarlettBuildConstants::kImageBase ||
      probe.image_size != ScarlettBuildConstants::kImageSize) {
    return false;
  }
  if (probe.sha256_hex.empty() || !ascii_iequals(probe.sha256_hex, ScarlettBuildConstants::kSha256)) {
    return false;
  }
  return true;
}

std::optional<GuestGpuAddress> GpuLinearPoolRange::translate_cpu_to_gpu(GuestCpuAddress cpu_va) const noexcept {
  if (span_bytes == 0ULL || cpu_va.value < cpu_base.value) {
    return std::nullopt;
  }
  const std::uint64_t delta = cpu_va.value - cpu_base.value;
  if (delta >= span_bytes) {
    return std::nullopt;
  }
  return GuestGpuAddress{gpu_base.value + delta};
}

std::optional<GuestCpuAddress> GpuLinearPoolRange::translate_gpu_to_cpu(GuestGpuAddress gpu_va) const noexcept {
  if (span_bytes == 0ULL || gpu_va.value < gpu_base.value) {
    return std::nullopt;
  }
  const std::uint64_t delta = gpu_va.value - gpu_base.value;
  if (delta >= span_bytes) {
    return std::nullopt;
  }
  return GuestCpuAddress{cpu_base.value + delta};
}

ConsoleFormatCompatibility map_console_dxgi_format(std::uint32_t console_dxgi,
                                                 bool wants_render_target,
                                                 bool wants_uav) noexcept {
  using project6::rhi::TextureFormat;
  ConsoleFormatCompatibility out;
  out.console_dxgi = console_dxgi;
  switch (console_dxgi) {
    case 28U:  // R8G8B8A8_UNORM
      out.host_format = TextureFormat::Rgba8Unorm;
      break;
    case 29U:  // R8G8B8A8_UNORM_SRGB
      out.host_format = TextureFormat::Rgba8Srgb;
      break;
    case 87U:  // B8G8R8A8_UNORM
      out.host_format = TextureFormat::Bgra8Unorm;
      break;
    case 91U:  // B8G8R8A8_UNORM_SRGB
      out.host_format = TextureFormat::Bgra8Srgb;
      break;
    case 41U:  // R32_FLOAT
      out.host_format = TextureFormat::R32Float;
      break;
    case 42U:  // R32_UINT (frequently aliased / written before read_as=67)
      out.host_format = TextureFormat::R32Uint;
      break;
    case 39U:  // R32_TYPELESS
    case 40U:  // D32_FLOAT
      out.host_format = TextureFormat::D32Float;
      out.needs_srv_typeless_view = true;
      out.needs_uav_twin_resource = wants_uav;
      break;
    case 10U:  // R16G16B16A16_FLOAT
      out.host_format = TextureFormat::Rgba16Float;
      break;
    case 2U:   // R32G32B32A32_FLOAT
      out.host_format = TextureFormat::Rgba32Float;
      break;
    case 71U:  // BC1_UNORM
    case 72U:  // BC1_UNORM_SRGB (linear carrier in RHI)
      out.host_format = TextureFormat::Bc1Unorm;
      break;
    case 77U:  // BC3_UNORM
      out.host_format = TextureFormat::Bc3Unorm;
      break;
    case 83U:  // BC5_UNORM
      out.host_format = TextureFormat::Bc5Unorm;
      break;
    case 98U:  // BC7_UNORM
      out.host_format = TextureFormat::Bc7Unorm;
      break;
    case 85U:  // B5G6R5_UNORM
    case 86U:  // B5G5R5A1_UNORM
    case 115U: // B4G4R4A4_UNORM
      out.host_format = TextureFormat::Rgba8Unorm;
      out.used_render_target_fallback = wants_render_target;
      out.needs_cpu_format_conversion = true;
      break;
    case 67U:  // R9G9B9E5_SHAREDEXP -> Sampled natively; promote to RGBA16F when RT/UAV written
      if (wants_render_target || wants_uav) {
        out.host_format = TextureFormat::Rgba16Float;
        out.used_render_target_fallback = true;
        out.needs_cpu_format_conversion = true;
      } else {
        out.host_format = TextureFormat::R9G9B9E5SharedExp;
      }
      break;
    case 20U:  // D32_FLOAT_S8X24_UINT
    case 45U:  // D24_UNORM_S8_UINT
    case 55U:  // D16_UNORM
      out.host_format = TextureFormat::D32Float;
      out.needs_srv_typeless_view = true;
      out.needs_uav_twin_resource = wants_uav;
      break;
    default:
      break;
  }
  return out;
}

std::optional<RawGrcBufferDesc> decode_grc_buffer_desc(std::span<const std::byte> raw_bytes_from_0x08) noexcept {
  // Expected slice starts at buffer +0x08 (stride, count_bits, flags, pool_bits = 9 bytes).
  if (raw_bytes_from_0x08.size() < 9U) {
    return std::nullopt;
  }
  RawGrcBufferDesc out;
  out.element_stride = read_u32(raw_bytes_from_0x08, 0U);
  out.element_count = static_cast<std::uint16_t>(read_u16(raw_bytes_from_0x08, 4U) & 0x0FFFU);
  out.flags = read_u16(raw_bytes_from_0x08, 6U);
  out.pool_bits = std::to_integer<std::uint8_t>(raw_bytes_from_0x08[8U]);
  const std::uint64_t raw_size =
      static_cast<std::uint64_t>(out.element_stride) * out.element_count;
  // Reproduces `0x006dc20`: flags & 7 != 0 rounds buffer byte size up to 16 bytes.
  const std::uint64_t aligned = ((out.flags & 0x07U) != 0U) ? ((raw_size + 15ULL) & ~15ULL) : raw_size;
  if (aligned > std::numeric_limits<std::uint32_t>::max()) {
    return std::nullopt;
  }
  out.byte_size = static_cast<std::uint32_t>(aligned);
  return out;
}

std::optional<RawGrcTextureDesc> decode_grc_texture_desc(
    std::span<const std::byte> raw_tex_desc_14b,
    project6::xbox::SwizzleMode swizzle_hint) noexcept {
  if (raw_tex_desc_14b.size() < 14U) {
    return std::nullopt;
  }
  RawGrcTextureDesc out;
  out.width = read_u16(raw_tex_desc_14b, 0U);
  out.height = read_u16(raw_tex_desc_14b, 2U);
  out.depth_or_array = read_u16(raw_tex_desc_14b, 4U);
  out.dimension = std::to_integer<std::uint8_t>(raw_tex_desc_14b[6U]);
  out.dxgi_format = std::to_integer<std::uint8_t>(raw_tex_desc_14b[7U]);
  out.sample_mode_index = std::to_integer<std::uint8_t>(raw_tex_desc_14b[9U]);
  out.mip_levels = std::max<std::uint8_t>(1U, std::to_integer<std::uint8_t>(raw_tex_desc_14b[0x0AU]));
  out.view_flags = std::to_integer<std::uint8_t>(raw_tex_desc_14b[0x0BU]);
  out.residency_flags = std::to_integer<std::uint8_t>(raw_tex_desc_14b[0x0CU]);
  out.usage_flags = std::to_integer<std::uint8_t>(raw_tex_desc_14b[0x0DU]);
  out.swizzle = swizzle_hint;
  if (out.width == 0U || out.height == 0U || out.depth_or_array == 0U) {
    return std::nullopt;
  }
  return out;
}

ScarlettRhiBridge::ScarlettRhiBridge(project6::rhi::Device& host_device,
                                     const AdapterActivationOptions& options)
    : host_device_(host_device),
      max_cached_shaders_(std::max<std::size_t>(1U, options.max_cached_shaders)),
      max_transfer_log_entries_(std::max<std::size_t>(1U, options.max_transfer_log_entries)) {
  if (!options.opt_in_enabled) {
    throw std::runtime_error("Scarlett ABI adapter is opt-in only and was not enabled");
  }
  if (!verify_build_identity(options.build_identity)) {
    throw std::runtime_error("Scarlett ABI adapter rejected unverified target executable identity");
  }
}

ScarlettRhiBridge::~ScarlettRhiBridge() {
  std::lock_guard lock(mutex_);
  pending_barriers_.clear();
  if (!pending_retirements_.empty() || !resources_.empty()) {
    host_device_.wait_idle();
    pending_retirements_.clear();
    resources_.clear();
  }
}

void ScarlettRhiBridge::set_linear_pool(const GpuLinearPoolRange& pool) noexcept {
  std::lock_guard lock(mutex_);
  pool_ = pool;
}

GpuLinearPoolRange ScarlettRhiBridge::linear_pool() const noexcept {
  std::lock_guard lock(mutex_);
  return pool_;
}

std::optional<HostResourceId> ScarlettRhiBridge::find_by_guest_cpu(GuestCpuAddress cpu) const noexcept {
  std::lock_guard lock(mutex_);
  const auto it = cpu_index_.find(cpu.value);
  return it != cpu_index_.end() ? std::optional<HostResourceId>(it->second) : std::nullopt;
}

std::optional<HostResourceId> ScarlettRhiBridge::find_by_guest_gpu(GuestGpuAddress gpu) const noexcept {
  std::lock_guard lock(mutex_);
  const auto it = gpu_index_.find(gpu.value);
  return it != gpu_index_.end() ? std::optional<HostResourceId>(it->second) : std::nullopt;
}

std::optional<TrackedResourceMetadata> ScarlettRhiBridge::resource_info(HostResourceId id) const noexcept {
  std::lock_guard lock(mutex_);
  const auto it = resources_.find(id.value);
  return it != resources_.end() ? std::optional<TrackedResourceMetadata>(it->second.meta) : std::nullopt;
}

ScarlettRhiBridge::Entry& ScarlettRhiBridge::require_entry_locked(HostResourceId id) {
  const auto it = resources_.find(id.value);
  if (it == resources_.end()) {
    throw std::invalid_argument("Unknown host resource ID in Scarlett ABI adapter");
  }
  return it->second;
}

void ScarlettRhiBridge::record_transfer_locked(TransferRecord rec) {
  if (transfers_.size() >= max_transfer_log_entries_) {
    transfers_.pop_front();
  }
  transfers_.push_back(rec);
}

std::size_t ScarlettRhiBridge::flush_barriers_locked() {
  if (pending_barriers_.empty()) {
    return 0U;
  }
  std::vector<project6::rhi::Device::TextureBarrier> tex_barriers;
  std::vector<project6::rhi::Device::BufferBarrier> buf_barriers;
  std::size_t dispatched = 0U;
  for (const auto& pb : pending_barriers_) {
    const auto it = resources_.find(pb.id.value);
    if (it == resources_.end()) {
      continue;
    }
    const auto rhi_state = to_rhi_state(pb.state);
    if (const auto* tex = std::get_if<project6::rhi::Device::Texture2D>(&it->second.handle)) {
      tex_barriers.push_back({tex, rhi_state, project6::rhi::Device::kAllMips});
    } else if (const auto* buf = std::get_if<project6::rhi::Device::Buffer>(&it->second.handle)) {
      buf_barriers.push_back({buf, rhi_state});
    }
    it->second.meta.state = pb.state;
    ++dispatched;
  }
  pending_barriers_.clear();
  if (!tex_barriers.empty() || !buf_barriers.empty()) {
    host_device_.transition_barriers(tex_barriers, buf_barriers);
  }
  return dispatched;
}

HostResourceId ScarlettRhiBridge::create_buffer_from_raw(std::span<const std::byte> raw_bytes_from_0x08,
                                                         GuestCpuAddress guest_cpu) {
  const auto decoded = decode_grc_buffer_desc(raw_bytes_from_0x08);
  if (!decoded.has_value() || decoded->byte_size == 0U) {
    throw std::invalid_argument("Invalid RAGE grcBuffer descriptor");
  }
  auto host_buf = host_device_.create_buffer(decoded->byte_size);
  std::lock_guard lock(mutex_);
  const auto gpu_va = pool_.translate_cpu_to_gpu(guest_cpu);
  const HostResourceId id{next_id_++};
  TrackedResourceMetadata meta;
  meta.id = id;
  meta.guest_cpu = guest_cpu;
  meta.guest_gpu = gpu_va;
  meta.byte_size = decoded->byte_size;
  meta.is_texture = false;

  cpu_index_[guest_cpu.value] = id;
  if (gpu_va.has_value()) {
    gpu_index_[gpu_va->value] = id;
  }
  resources_.emplace(id.value, Entry{meta, std::move(host_buf)});
  return id;
}

HostResourceId ScarlettRhiBridge::create_texture2d_from_raw(
    std::span<const std::byte> raw_tex_desc_14b,
    GuestCpuAddress guest_cpu,
    project6::xbox::SwizzleMode swizzle,
    std::uint32_t first_resident_mip,
    bool render_target) {
  const auto decoded = decode_grc_texture_desc(raw_tex_desc_14b, swizzle);
  if (!decoded.has_value() || decoded->dimension != 2U) {
    throw std::invalid_argument("Scarlett ABI bridge supports valid 2D grcTexture descriptors");
  }
  if (first_resident_mip >= decoded->mip_levels) {
    throw std::invalid_argument("Resident mip index exceeds texture mip chain");
  }
  const auto compat = map_console_dxgi_format(decoded->dxgi_format, render_target, decoded->wants_uav());
  if (!compat.host_format.has_value()) {
    throw std::invalid_argument("Unsupported console DXGI texture format for host RHI creation");
  }
  const auto usage = render_target ? project6::rhi::TextureUsage::RenderTarget
                                   : project6::rhi::TextureUsage::Sampled;
  auto host_tex = host_device_.create_texture2d(
      decoded->width, decoded->height, *compat.host_format, usage, decoded->mip_levels);
  std::lock_guard lock(mutex_);
  const auto gpu_va = pool_.translate_cpu_to_gpu(guest_cpu);
  const HostResourceId id{next_id_++};
  TrackedResourceMetadata meta;
  meta.id = id;
  meta.guest_cpu = guest_cpu;
  meta.guest_gpu = gpu_va;
  meta.byte_size = 0;  // Host RHI manages D3D12 subresource footprint internally.
  meta.is_texture = true;
  meta.first_resident_mip = first_resident_mip;
  meta.mip_levels = decoded->mip_levels;
  meta.host_format = *compat.host_format;

  cpu_index_[guest_cpu.value] = id;
  if (gpu_va.has_value()) {
    gpu_index_[gpu_va->value] = id;
  }
  resources_.emplace(id.value, Entry{meta, std::move(host_tex)});
  return id;
}

void ScarlettRhiBridge::upload_buffer(HostResourceId id, std::size_t offset, std::span<const std::byte> bytes) {
  std::lock_guard lock(mutex_);
  flush_barriers_locked();
  auto& entry = require_entry_locked(id);
  auto* buf = std::get_if<project6::rhi::Device::Buffer>(&entry.handle);
  if (!buf) {
    throw std::invalid_argument("Target resource is not a host buffer");
  }
  host_device_.upload(*buf, offset, bytes);
  entry.meta.state = EngineResourceState::Common;
  record_transfer_locked({TransferDirection::GuestToHost, id, 0U, bytes.size(), next_fence_++});
}

void ScarlettRhiBridge::upload_texture_raw(HostResourceId id, std::span<const std::byte> packed_bytes, std::uint32_t mip) {
  std::lock_guard lock(mutex_);
  flush_barriers_locked();
  auto& entry = require_entry_locked(id);
  auto* tex = std::get_if<project6::rhi::Device::Texture2D>(&entry.handle);
  if (!tex) {
    throw std::invalid_argument("Target resource is not a host Texture2D");
  }
  host_device_.upload(*tex, packed_bytes, mip);
  entry.meta.state = EngineResourceState::Common;
  record_transfer_locked({TransferDirection::GuestToHost, id, mip, packed_bytes.size(), next_fence_++});
}

HostResourceId ScarlettRhiBridge::create_depth_stencil_from_raw(
    std::span<const std::byte> raw_tex_desc_14b,
    GuestCpuAddress guest_cpu,
    std::optional<GuestCpuAddress> twin_uav_cpu) {
  const auto decoded = decode_grc_texture_desc(raw_tex_desc_14b, project6::xbox::SwizzleMode::Sw64KBZX);
  if (!decoded.has_value() || decoded->dimension != 2U) {
    throw std::invalid_argument("Scarlett ABI bridge supports valid 2D depth-stencil grcTexture descriptors");
  }
  auto depth_tex = host_device_.create_texture2d(
      decoded->width, decoded->height, project6::rhi::TextureFormat::D32Float,
      project6::rhi::TextureUsage::DepthStencil, 1U);
  std::optional<project6::rhi::Device::Texture2D> twin_tex;
  if (decoded->wants_uav() || twin_uav_cpu.has_value()) {
    twin_tex = host_device_.create_texture2d(
        decoded->width, decoded->height, project6::rhi::TextureFormat::R32Uint,
        project6::rhi::TextureUsage::RenderTarget, 1U);
  }
  std::lock_guard lock(mutex_);
  const auto gpu_va = pool_.translate_cpu_to_gpu(guest_cpu);
  const HostResourceId depth_id{next_id_++};
  TrackedResourceMetadata depth_meta;
  depth_meta.id = depth_id;
  depth_meta.guest_cpu = guest_cpu;
  depth_meta.guest_gpu = gpu_va;
  depth_meta.is_texture = true;
  depth_meta.mip_levels = 1U;
  depth_meta.host_format = project6::rhi::TextureFormat::D32Float;

  if (twin_tex.has_value()) {
    const HostResourceId twin_id{next_id_++};
    TrackedResourceMetadata twin_meta;
    twin_meta.id = twin_id;
    twin_meta.guest_cpu = twin_uav_cpu.value_or(GuestCpuAddress{0});
    if (twin_uav_cpu.has_value()) {
      twin_meta.guest_gpu = pool_.translate_cpu_to_gpu(*twin_uav_cpu);
      cpu_index_[twin_uav_cpu->value] = twin_id;
      if (twin_meta.guest_gpu.has_value()) {
        gpu_index_[twin_meta.guest_gpu->value] = twin_id;
      }
    }
    twin_meta.is_texture = true;
    twin_meta.mip_levels = 1U;
    twin_meta.host_format = project6::rhi::TextureFormat::R32Uint;
    resources_.emplace(twin_id.value, Entry{twin_meta, std::move(*twin_tex)});
    depth_meta.depth_uav_twin = twin_id;
  }

  cpu_index_[guest_cpu.value] = depth_id;
  if (gpu_va.has_value()) {
    gpu_index_[gpu_va->value] = depth_id;
  }
  resources_.emplace(depth_id.value, Entry{depth_meta, std::move(depth_tex)});
  return depth_id;
}

void ScarlettRhiBridge::clear_depth(HostResourceId depth_id, float depth) {
  std::lock_guard lock(mutex_);
  flush_barriers_locked();
  auto& entry = require_entry_locked(depth_id);
  auto* tex = std::get_if<project6::rhi::Device::Texture2D>(&entry.handle);
  if (!tex) {
    throw std::invalid_argument("Resource is not a host Texture2D");
  }
  host_device_.clear_depth(*tex, depth);
  entry.meta.state = EngineResourceState::Common;
}

void ScarlettRhiBridge::sync_depth_uav_twin(HostResourceId depth_id) {
  std::lock_guard lock(mutex_);
  flush_barriers_locked();
  const auto& depth_entry = require_entry_locked(depth_id);
  if (!depth_entry.meta.depth_uav_twin.has_value()) {
    throw std::invalid_argument("Depth resource does not have a registered UAV twin");
  }
  auto& src_entry = require_entry_locked(depth_id);
  auto& dst_entry = require_entry_locked(*depth_entry.meta.depth_uav_twin);
  auto* src_tex = std::get_if<project6::rhi::Device::Texture2D>(&src_entry.handle);
  auto* dst_tex = std::get_if<project6::rhi::Device::Texture2D>(&dst_entry.handle);
  if (!src_tex || !dst_tex) {
    throw std::invalid_argument("Depth/UAV twin requires Texture2D resources");
  }
  host_device_.copy_reinterpret(*src_tex, *dst_tex, 0U, 0U);
  src_entry.meta.state = EngineResourceState::Common;
  dst_entry.meta.state = EngineResourceState::Common;
  record_transfer_locked({TransferDirection::DeviceToDevice, *depth_entry.meta.depth_uav_twin, 0U, 0U, next_fence_++});
}

void ScarlettRhiBridge::reinterpret_view_copy(HostResourceId written_id,
                                              HostResourceId read_id,
                                              std::uint32_t source_mip,
                                              std::uint32_t destination_mip) {
  std::lock_guard lock(mutex_);
  flush_barriers_locked();
  auto& src_entry = require_entry_locked(written_id);
  auto& dst_entry = require_entry_locked(read_id);
  auto* src_tex = std::get_if<project6::rhi::Device::Texture2D>(&src_entry.handle);
  auto* dst_tex = std::get_if<project6::rhi::Device::Texture2D>(&dst_entry.handle);
  if (!src_tex || !dst_tex) {
    throw std::invalid_argument("Reinterpret view copy requires Texture2D resources");
  }
  host_device_.copy_reinterpret(*src_tex, *dst_tex, source_mip, destination_mip);
  src_entry.meta.state = EngineResourceState::Common;
  dst_entry.meta.state = EngineResourceState::Common;
  record_transfer_locked({TransferDirection::DeviceToDevice, read_id, destination_mip, 0U, next_fence_++});
}

CachedShaderMetadata ScarlettRhiBridge::unpack_and_register_shader(
    std::uint64_t shader_key,
    std::span<const std::byte> dce7_blob) {
  auto unpacked = project6::inspection::unpack_dce7_shader_blob(dce7_blob);
  auto inv = project6::inspection::inventory_shader_container(unpacked);
  CachedShaderMetadata value{shader_key, std::move(unpacked), std::move(inv)};
  std::lock_guard lock(mutex_);
  const auto existing = shader_cache_.find(shader_key);
  if (existing != shader_cache_.end()) {
    shader_lru_.splice(shader_lru_.begin(), shader_lru_, existing->second.lru_it);
    existing->second.metadata = value;
    return value;
  }
  while (shader_cache_.size() >= max_cached_shaders_ && !shader_lru_.empty()) {
    const std::uint64_t victim = shader_lru_.back();
    shader_lru_.pop_back();
    shader_cache_.erase(victim);
  }
  shader_lru_.push_front(shader_key);
  shader_cache_.emplace(shader_key, ShaderCacheEntry{value, shader_lru_.begin()});
  return value;
}

std::optional<CachedShaderMetadata> ScarlettRhiBridge::find_cached_shader(std::uint64_t shader_key) noexcept {
  std::lock_guard lock(mutex_);
  const auto it = shader_cache_.find(shader_key);
  if (it == shader_cache_.end()) {
    return std::nullopt;
  }
  shader_lru_.splice(shader_lru_.begin(), shader_lru_, it->second.lru_it);
  return it->second.metadata;
}

std::size_t ScarlettRhiBridge::shader_cache_size() const noexcept {
  std::lock_guard lock(mutex_);
  return shader_cache_.size();
}

void ScarlettRhiBridge::upload_tiled_texture_subresource(HostResourceId id,
                                                        const RawGrcTextureDesc& guest_desc,
                                                        std::uint32_t mip,
                                                        std::span<const std::byte> guest_tiled_bytes) {
  project6::xbox::TextureDesc xb_desc;
  xb_desc.dimension = project6::xbox::TextureDimension::Tex2D;
  xb_desc.width = guest_desc.width;
  xb_desc.height = guest_desc.height;
  xb_desc.depth_or_array = guest_desc.depth_or_array;
  xb_desc.mip_levels = guest_desc.mip_levels;
  xb_desc.dxgi_format = guest_desc.dxgi_format;
  xb_desc.swizzle = guest_desc.swizzle;
  const auto layout = project6::xbox::compute_texture_layout(xb_desc);
  if (layout.error != project6::xbox::LayoutError::None || layout.planes.empty()) {
    throw std::runtime_error("Failed to compute Xbox tiled texture layout");
  }
  const auto& plane = layout.planes[0].layout;
  if (mip >= plane.mips.size()) {
    throw std::invalid_argument("Mip index exceeds guest texture layout");
  }
  const auto& ml = plane.mips[mip];
  const std::size_t row_pitch = static_cast<std::size_t>(ml.width_elements) * plane.element_bytes;
  std::vector<std::byte> linear(row_pitch * ml.height_elements);
  const auto err = plane.detile(guest_tiled_bytes, mip, 0U, linear, row_pitch, linear.size());
  if (err != project6::xbox::LayoutError::None) {
    throw std::runtime_error("Guest tiled texture subresource detile failed or buffer too small");
  }
  std::lock_guard lock(mutex_);
  flush_barriers_locked();
  auto& entry = require_entry_locked(id);
  auto* tex = std::get_if<project6::rhi::Device::Texture2D>(&entry.handle);
  if (!tex) {
    throw std::invalid_argument("Target resource is not a host Texture2D");
  }
  host_device_.upload(*tex, linear, mip);
  entry.meta.state = EngineResourceState::Common;
  record_transfer_locked({TransferDirection::GuestToHost, id, mip, linear.size(), next_fence_++});
}

void ScarlettRhiBridge::transition_resource(HostResourceId id, EngineResourceState new_state) {
  std::lock_guard lock(mutex_);
  auto& entry = require_entry_locked(id);
  entry.meta.state = new_state;
  pending_barriers_.push_back(PendingBarrier{id, new_state});
}

std::size_t ScarlettRhiBridge::flush_barriers() {
  std::lock_guard lock(mutex_);
  return flush_barriers_locked();
}

std::size_t ScarlettRhiBridge::pending_barrier_count() const noexcept {
  std::lock_guard lock(mutex_);
  return pending_barriers_.size();
}

void ScarlettRhiBridge::blit_resident(HostResourceId source,
                                      HostResourceId destination,
                                      const project6::rhi::BlitOptions& opts) {
  std::lock_guard lock(mutex_);
  flush_barriers_locked();
  auto& src_entry = require_entry_locked(source);
  auto& dst_entry = require_entry_locked(destination);
  auto* src_tex = std::get_if<project6::rhi::Device::Texture2D>(&src_entry.handle);
  auto* dst_tex = std::get_if<project6::rhi::Device::Texture2D>(&dst_entry.handle);
  if (!src_tex || !dst_tex) {
    throw std::invalid_argument("Blit requires Texture2D source and destination");
  }
  project6::rhi::BlitOptions clamped = opts;
  clamped.source_mip = std::max(opts.source_mip, src_entry.meta.first_resident_mip);
  host_device_.blit(*src_tex, *dst_tex, clamped);
  src_entry.meta.state = EngineResourceState::Common;
  dst_entry.meta.state = EngineResourceState::Common;
  record_transfer_locked({TransferDirection::DeviceToDevice, destination, 0U, 0U, next_fence_++});
}

std::vector<std::byte> ScarlettRhiBridge::readback_texture_mip(HostResourceId id, std::uint32_t mip) {
  std::lock_guard lock(mutex_);
  flush_barriers_locked();
  auto& entry = require_entry_locked(id);
  auto* tex = std::get_if<project6::rhi::Device::Texture2D>(&entry.handle);
  if (!tex) {
    throw std::invalid_argument("Resource is not a host Texture2D");
  }
  auto data = host_device_.readback(*tex, mip);
  entry.meta.state = EngineResourceState::Common;
  record_transfer_locked({TransferDirection::HostToGuest, id, mip, data.size(), next_fence_++});
  return data;
}

std::vector<std::byte> ScarlettRhiBridge::readback_buffer(HostResourceId id,
                                                          std::size_t offset,
                                                          std::size_t bytes) {
  std::lock_guard lock(mutex_);
  flush_barriers_locked();
  auto& entry = require_entry_locked(id);
  auto* buf = std::get_if<project6::rhi::Device::Buffer>(&entry.handle);
  if (!buf) {
    throw std::invalid_argument("Resource is not a host Buffer");
  }
  auto data = host_device_.readback(*buf, offset, bytes);
  entry.meta.state = EngineResourceState::Common;
  record_transfer_locked({TransferDirection::HostToGuest, id, 0U, bytes, next_fence_++});
  return data;
}

void ScarlettRhiBridge::schedule_retire(HostResourceId id, std::uint64_t completion_fence) {
  std::lock_guard lock(mutex_);
  const auto it = resources_.find(id.value);
  if (it == resources_.end()) {
    throw std::invalid_argument("Cannot schedule retirement of unknown resource");
  }
  const std::uint64_t host_fence = host_device_.current_fence();
  cpu_index_.erase(it->second.meta.guest_cpu.value);
  if (it->second.meta.guest_gpu.has_value()) {
    gpu_index_.erase(it->second.meta.guest_gpu->value);
  }
  pending_barriers_.erase(
      std::remove_if(pending_barriers_.begin(), pending_barriers_.end(),
                     [&](const PendingBarrier& pb) { return pb.id == id; }),
      pending_barriers_.end());
  pending_retirements_.push_back(PendingRetirement{completion_fence, host_fence, std::move(it->second)});
  resources_.erase(it);
}

std::size_t ScarlettRhiBridge::retire_completed_fences(std::uint64_t completed_fence) {
  std::vector<PendingRetirement> expired;
  std::uint64_t max_host_fence = 0ULL;
  {
    std::lock_guard lock(mutex_);
    auto it = std::partition(pending_retirements_.begin(), pending_retirements_.end(),
                             [&](const PendingRetirement& p) { return p.completion_fence > completed_fence; });
    for (auto move_it = it; move_it != pending_retirements_.end(); ++move_it) {
      max_host_fence = std::max(max_host_fence, move_it->host_queue_fence);
      expired.push_back(std::move(*move_it));
    }
    pending_retirements_.erase(it, pending_retirements_.end());
  }
  // Wait for GPU completion strictly BEFORE destroying moved-out D3D12 resource handles in `expired`.
  if (!expired.empty() && max_host_fence > 0ULL) {
    if (host_device_.completed_fence() < max_host_fence) {
      host_device_.wait_fence(max_host_fence);
    }
  }
  const std::size_t retired = expired.size();
  expired.clear();
  return retired;
}

std::size_t ScarlettRhiBridge::live_resource_count() const noexcept {
  std::lock_guard lock(mutex_);
  return resources_.size();
}

std::size_t ScarlettRhiBridge::pending_retirement_count() const noexcept {
  std::lock_guard lock(mutex_);
  return pending_retirements_.size();
}

std::vector<TransferRecord> ScarlettRhiBridge::transfer_log() const {
  std::lock_guard lock(mutex_);
  return {transfers_.begin(), transfers_.end()};
}

}  // namespace project6::scarlett_abi

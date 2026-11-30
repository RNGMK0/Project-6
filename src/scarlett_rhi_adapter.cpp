#include "project6/scarlett_rhi_adapter.hpp"

#include <algorithm>
#include <cctype>
#include <limits>
#include <new>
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
  out.element_count = read_u32(raw_bytes_from_0x08, 0U);
  out.element_stride = static_cast<std::uint16_t>(read_u16(raw_bytes_from_0x08, 4U) & 0x0FFFU);
  out.flags = read_u16(raw_bytes_from_0x08, 6U);
  out.pool_bits = std::to_integer<std::uint8_t>(raw_bytes_from_0x08[8U]);
  const std::uint64_t raw_size =
      static_cast<std::uint64_t>(out.element_stride) * out.element_count;
  // Reproduces `0x006dc20`: flags & 7 != 0 rounds buffer byte size up to 16 bytes.
  const std::uint64_t aligned = ((out.flags & 0x07U) != 0U) ? ((raw_size + 15ULL) & ~15ULL) : raw_size;
  if (aligned > std::numeric_limits<std::uint32_t>::max()) {
    return std::nullopt;
  }
  out.backing_bytes = static_cast<std::uint32_t>(raw_size);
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
  if (options.xmem_arena_span != 0ULL) {
    constexpr auto page = XmemPageGeometry::kVirtualPageBytes;
    if (options.xmem_arena_base == 0ULL || (options.xmem_arena_base % page) != 0ULL ||
        (options.xmem_arena_span % page) != 0ULL ||
        options.xmem_arena_base > std::numeric_limits<std::uint64_t>::max() - options.xmem_arena_span) {
      throw std::invalid_argument("Scarlett XMem arena requires a nonzero 4 KiB-aligned base and span");
    }
    xmem_arena_base_ = options.xmem_arena_base;
    xmem_arena_span_ = options.xmem_arena_span;
    xmem_arena_free_.push_back(XmemVaRange{xmem_arena_base_, xmem_arena_span_});
  }
  if (options.xmem_tools_working_set_bytes != 0ULL) {
    if (options.xmem_tools_working_set_bytes >
        static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
      throw std::length_error("Scarlett XMem tools working set exceeds the host allocation size range");
    }
    // Devkit tools RAM modeled as an explicit host buffer; nothing is reported as available unless
    // the caller configured it, so a retail PC keeps signalling tools memory absent.
    xmem_tools_working_set_.assign(static_cast<std::size_t>(options.xmem_tools_working_set_bytes), std::byte{0});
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

std::optional<HostResourceId> ScarlettRhiBridge::create_observed_buffer(
    const ObservedBufferBinding& binding, std::span<const std::byte> initial_bytes,
    std::uint64_t* completed_copy_fence) {
  if (completed_copy_fence) *completed_copy_fence = 0;
  if (binding.object == 0 || binding.original_resource == 0 || binding.backing.value == 0 ||
      binding.gpu_address.value == 0 || initial_bytes.empty()) return std::nullopt;

  std::lock_guard lock(mutex_);
  if (observed_buffer_index_.contains(binding.object) || cpu_index_.contains(binding.backing.value) ||
      gpu_index_.contains(binding.gpu_address.value)) return std::nullopt;

  auto buffer = host_device_.create_buffer(initial_bytes.size());
  const auto copy_fence = host_device_.upload_with_copy_fence(buffer, 0, initial_bytes);
  const HostResourceId id{next_id_++};
  TrackedResourceMetadata meta;
  meta.id = id;
  meta.guest_cpu = binding.backing;
  meta.guest_gpu = binding.gpu_address;
  meta.byte_size = initial_bytes.size();

  try {
    resources_.emplace(id.value, Entry{meta, std::move(buffer), binding.object, binding.original_resource});
    observed_buffer_index_.emplace(binding.object, id);
    cpu_index_.emplace(binding.backing.value, id);
    gpu_index_.emplace(binding.gpu_address.value, id);
    record_transfer_locked({TransferDirection::GuestToHost, id, 0U, initial_bytes.size(), next_fence_++});
  } catch (...) {
    gpu_index_.erase(binding.gpu_address.value);
    cpu_index_.erase(binding.backing.value);
    observed_buffer_index_.erase(binding.object);
    resources_.erase(id.value);
    throw;
  }
  if (completed_copy_fence) *completed_copy_fence = copy_fence;
  return id;
}

std::optional<HostResourceId> ScarlettRhiBridge::find_observed_buffer(std::uint64_t object) const noexcept {
  std::lock_guard lock(mutex_);
  const auto it = observed_buffer_index_.find(object);
  return it != observed_buffer_index_.end() ? std::optional<HostResourceId>(it->second) : std::nullopt;
}

bool ScarlettRhiBridge::retire_observed_buffer(HostResourceId expected, std::uint64_t object,
    std::uint64_t original_resource, GuestCpuAddress backing, std::uint64_t completion_fence) {
  std::lock_guard lock(mutex_);
  const auto entry = resources_.find(expected.value);
  if (object == 0 || entry == resources_.end() || entry->second.observed_object != object ||
      entry->second.observed_original_resource != original_resource || entry->second.meta.guest_cpu != backing) {
    return false;
  }
  schedule_retire_locked(expected, completion_fence);
  return true;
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

bool ScarlettRhiBridge::bind_observed_buffer_srv(HostResourceId id, std::uint64_t* fence) {
  if (fence == nullptr) {
    throw std::invalid_argument("bind_observed_buffer_srv requires an output fence");
  }
  std::lock_guard lock(mutex_);
  flush_barriers_locked();
  auto it = resources_.find(id.value);
  if (it == resources_.end()) {
    return false;
  }
  auto* buffer = std::get_if<project6::rhi::Device::Buffer>(&it->second.handle);
  if (buffer == nullptr) {
    return false;
  }
  *fence = host_device_.bind_buffer_srv(*buffer);
  return true;
}

void ScarlettRhiBridge::schedule_retire(HostResourceId id, std::uint64_t completion_fence) {
  std::lock_guard lock(mutex_);
  schedule_retire_locked(id, completion_fence);
}

void ScarlettRhiBridge::schedule_retire_locked(HostResourceId id, std::uint64_t completion_fence) {
  const auto it = resources_.find(id.value);
  if (it == resources_.end()) {
    throw std::invalid_argument("Cannot schedule retirement of unknown resource");
  }
  const std::uint64_t host_fence = host_device_.current_fence();
  const auto cpu_address = it->second.meta.guest_cpu;
  const auto gpu_address = it->second.meta.guest_gpu;
  const auto observed_object = it->second.observed_object;
  pending_retirements_.emplace_back(completion_fence, host_fence, std::move(it->second));

  if (observed_object != 0) observed_buffer_index_.erase(observed_object);
  // A newer resource may already own either address lookup.
  const auto cpu = cpu_index_.find(cpu_address.value);
  if (cpu != cpu_index_.end() && cpu->second == id) {
    cpu_index_.erase(cpu);
  }
  if (gpu_address) {
    const auto gpu = gpu_index_.find(gpu_address->value);
    if (gpu != gpu_index_.end() && gpu->second == id) {
      gpu_index_.erase(gpu);
    }
  }
  pending_barriers_.erase(
      std::remove_if(pending_barriers_.begin(), pending_barriers_.end(),
                     [&](const PendingBarrier& pb) { return pb.id == id; }),
      pending_barriers_.end());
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

bool ScarlettRhiBridge::retire_completed_resource(HostResourceId id, std::uint64_t completed_fence) {
  const auto host_completed = host_device_.completed_fence();
  if (host_completed == std::numeric_limits<std::uint64_t>::max()) return false;
  const auto observed = std::min(completed_fence, host_completed);
  std::optional<PendingRetirement> retired;
  {
    std::lock_guard lock(mutex_);
    const auto entry = std::find_if(pending_retirements_.begin(), pending_retirements_.end(),
        [&](const PendingRetirement& value) { return value.entry.meta.id == id; });
    if (entry == pending_retirements_.end() || entry->completion_fence > observed ||
        entry->host_queue_fence > host_completed) return false;
    retired.emplace(std::move(*entry));
    pending_retirements_.erase(entry);
  }
  return true;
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

namespace {

constexpr std::uint64_t xmem_align_up(std::uint64_t value, std::uint64_t alignment) noexcept {
  return ((value + alignment - 1ULL) / alignment) * alignment;
}

}  // namespace

GuestCpuAddress ScarlettRhiBridge::xmem_virtual_alloc(GuestCpuAddress requested_base,
                                                     std::uint64_t bytes,
                                                     XmemPageFlags flags) {
  constexpr auto page = XmemPageGeometry::kVirtualPageBytes;
  if (bytes == 0ULL) {
    throw std::invalid_argument("XMemVirtualAlloc requires a nonzero reservation size");
  }
  if (requested_base.value != 0ULL && (requested_base.value % page) != 0ULL) {
    throw std::invalid_argument("XMemVirtualAlloc requires a 4 KiB-aligned guest base");
  }
  if (bytes > std::numeric_limits<std::uint64_t>::max() - (page - 1ULL)) {
    throw std::overflow_error("XMemVirtualAlloc reservation size overflows the guest address space");
  }
  const std::uint64_t aligned_bytes = xmem_align_up(bytes, page);
  std::lock_guard lock(mutex_);
  if (requested_base.value == 0ULL) {
    if (xmem_arena_base_ == 0ULL) {
      throw std::logic_error(
          "XMemVirtualAlloc with a null base requires a configured guest arena (gap G3); the bridge "
          "does not invent guest address ranges");
    }
    const std::uint64_t arena_base = xmem_arena_allocate_locked(aligned_bytes, page);
    xmem_reservations_.push_back(XmemReservation{arena_base, aligned_bytes, flags, true});
    return GuestCpuAddress{arena_base};
  }
  if (requested_base.value > std::numeric_limits<std::uint64_t>::max() - aligned_bytes) {
    throw std::overflow_error("XMemVirtualAlloc reservation range overflows the guest address space");
  }
  const std::uint64_t end = requested_base.value + aligned_bytes;
  if (xmem_arena_base_ != 0ULL && requested_base.value < xmem_arena_base_ + xmem_arena_span_ &&
      xmem_arena_base_ < end) {
    throw std::invalid_argument("XMemVirtualAlloc reservations cannot overlap the bridge's guest arena");
  }
  for (const auto& reservation : xmem_reservations_) {
    if (requested_base.value < reservation.base + reservation.bytes && reservation.base < end) {
      throw std::invalid_argument("XMemVirtualAlloc reservation overlaps an existing guest range");
    }
  }
  xmem_reservations_.push_back(XmemReservation{requested_base.value, aligned_bytes, flags, false});
  return requested_base;
}

void ScarlettRhiBridge::xmem_virtual_free(GuestCpuAddress base, std::uint64_t bytes) {
  std::lock_guard lock(mutex_);
  if (xmem_crt_allocations_.find(base.value) != xmem_crt_allocations_.end()) {
    throw std::logic_error("XMemVirtualFree cannot release a live XMemAlloc allocation; use XMemFree");
  }
  const auto it = std::find_if(xmem_reservations_.begin(), xmem_reservations_.end(),
                               [&](const XmemReservation& r) { return r.base == base.value; });
  if (it == xmem_reservations_.end()) {
    throw std::invalid_argument("XMemVirtualFree received a base that was never reserved");
  }
  if (bytes != 0ULL && bytes != it->bytes) {
    throw std::invalid_argument("XMemVirtualFree must release the whole reservation this shim created");
  }
  const std::uint64_t end = it->base + it->bytes;
  for (const auto& mapping : xmem_mappings_) {
    if (mapping.base < end && it->base < mapping.base + mapping.bytes) {
      throw std::logic_error("XMemVirtualFree requires unmapping native physical pages first");
    }
  }
  const bool arena_owned = it->arena_owned;
  const std::uint64_t reserved_base = it->base;
  const std::uint64_t reserved_bytes = it->bytes;
  xmem_reservations_.erase(it);
  if (arena_owned) {
    xmem_arena_release_locked(reserved_base, reserved_bytes);
  }
}

std::uint32_t ScarlettRhiBridge::xmem_allocate_physical_pages(std::uint64_t bytes) {
  constexpr auto page = XmemPageGeometry::kPhysicalPageBytes;
  if (bytes == 0ULL) {
    throw std::invalid_argument("XMemAllocatePhysicalPages requires a nonzero size");
  }
  if (bytes > std::numeric_limits<std::uint64_t>::max() - (page - 1ULL)) {
    throw std::overflow_error("XMemAllocatePhysicalPages size overflows the physical page count");
  }
  const std::uint64_t aligned = xmem_align_up(bytes, page);
  if (aligned > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max())) {
    throw std::length_error("XMemAllocatePhysicalPages exceeds the host allocation size range");
  }
  // Real native backing: a device buffer goes through the retirable placed-heap suballocator.
  auto buffer = host_device_.create_buffer(static_cast<std::size_t>(aligned));

  // Physical pages are zero-filled on allocation. Fill through the bounded staging ring in slices
  // that fit it, so this path never falls back to a per-allocation committed staging buffer.
  const auto device_stats = host_device_.memory_stats();
  const auto page_size = static_cast<std::size_t>(page);
  std::size_t chunk_bytes = std::max<std::size_t>(2U * page_size, device_stats.staging_ring_capacity_bytes / 2U);
  if (device_stats.staging_ring_capacity_bytes > 0U) {
    chunk_bytes = std::min<std::size_t>(chunk_bytes, device_stats.staging_ring_capacity_bytes);
  }
  chunk_bytes = std::min<std::size_t>(chunk_bytes, static_cast<std::size_t>(aligned));
  if (chunk_bytes == 0U) {
    throw std::logic_error("XMemAllocatePhysicalPages requires a nonempty staging ring");
  }
  const std::vector<std::byte> zeros(chunk_bytes, std::byte{0});
  for (std::uint64_t offset = 0ULL; offset < aligned; offset += static_cast<std::uint64_t>(chunk_bytes)) {
    const auto slice = static_cast<std::size_t>(
        std::min<std::uint64_t>(static_cast<std::uint64_t>(chunk_bytes), aligned - offset));
    host_device_.enqueue_upload(buffer, static_cast<std::size_t>(offset),
                               std::span<const std::byte>(zeros.data(), slice));
  }

  std::lock_guard lock(mutex_);
  const std::uint32_t pool = next_xmem_pool_++;
  xmem_pools_.emplace(pool, std::make_unique<XmemPagePool>(std::move(buffer), aligned));
  xmem_staged_upload_bytes_ += aligned;
  return pool;
}

void ScarlettRhiBridge::xmem_free_physical_pages(std::uint32_t pool) {
  std::lock_guard lock(mutex_);
  const auto it = xmem_pools_.find(pool);
  if (it == xmem_pools_.end()) {
    throw std::invalid_argument("XMemFreePhysicalPages received an unknown physical page pool");
  }
  for (const auto& mapping : xmem_mappings_) {
    if (mapping.pool == pool) {
      throw std::logic_error("XMemFreePhysicalPages requires unmapping the pool's guest ranges first");
    }
  }
  // The buffer destructor retires its queue fences and then returns the placed block to the heap.
  xmem_pools_.erase(it);
}

void ScarlettRhiBridge::xmem_map_physical_pages(GuestCpuAddress destination, std::uint32_t pool,
                                                std::uint64_t pool_offset_bytes, std::uint64_t bytes) {
  constexpr auto page = XmemPageGeometry::kPhysicalPageBytes;
  if (bytes == 0ULL || (bytes % page) != 0ULL) {
    throw std::invalid_argument("XMemMapPhysicalPages size must be a nonzero multiple of 64 KiB pages");
  }
  if ((destination.value % page) != 0ULL) {
    throw std::invalid_argument("XMemMapPhysicalPages destination must be 64 KiB page aligned");
  }
  if ((pool_offset_bytes % page) != 0ULL) {
    throw std::invalid_argument("XMemMapPhysicalPages pool offset must be 64 KiB page aligned");
  }
  if (destination.value > std::numeric_limits<std::uint64_t>::max() - bytes) {
    throw std::overflow_error("XMemMapPhysicalPages destination range overflows the guest address space");
  }
  std::lock_guard lock(mutex_);
  const auto pool_it = xmem_pools_.find(pool);
  if (pool_it == xmem_pools_.end()) {
    throw std::invalid_argument("XMemMapPhysicalPages received an unknown physical page pool");
  }
  if (pool_offset_bytes > pool_it->second->bytes ||
      bytes > pool_it->second->bytes - pool_offset_bytes) {
    throw std::out_of_range("XMemMapPhysicalPages range exceeds the committed physical pages");
  }
  check_xmem_mapping_target_locked(destination.value, bytes);
  const auto insert_at = std::find_if(xmem_mappings_.begin(), xmem_mappings_.end(),
                                      [&](const XmemMapping& m) { return m.base > destination.value; });
  xmem_mappings_.insert(insert_at,
                        XmemMapping{destination.value, bytes, pool, pool_offset_bytes, 0ULL});
}

void ScarlettRhiBridge::xmem_map_physical_pages_scatter(GuestCpuAddress destination,
                                                       std::span<const XmemScatterRange> ranges) {
  constexpr auto page = XmemPageGeometry::kPhysicalPageBytes;
  if (ranges.empty()) {
    throw std::invalid_argument("XMemMapPhysicalPagesScatter requires at least one committed page run");
  }
  if ((destination.value % page) != 0ULL) {
    throw std::invalid_argument("XMemMapPhysicalPagesScatter destination must be 64 KiB page aligned");
  }
  std::uint64_t total = 0ULL;
  for (const auto& range : ranges) {
    if (range.bytes == 0ULL || (range.bytes % page) != 0ULL) {
      throw std::invalid_argument(
          "XMemMapPhysicalPagesScatter ranges must be nonzero multiples of 64 KiB pages");
    }
    if ((range.pool_offset_bytes % page) != 0ULL) {
      throw std::invalid_argument("XMemMapPhysicalPagesScatter pool offsets must be 64 KiB page aligned");
    }
    if (total > std::numeric_limits<std::uint64_t>::max() - range.bytes) {
      throw std::overflow_error("XMemMapPhysicalPagesScatter range total overflows the guest address space");
    }
    total += range.bytes;
  }
  if (destination.value > std::numeric_limits<std::uint64_t>::max() - total) {
    throw std::overflow_error("XMemMapPhysicalPagesScatter destination overflows the guest address space");
  }
  std::lock_guard lock(mutex_);
  // Validate every run against its committed pool before mutating the page table, so a rejected
  // scatter leaves the mapping state exactly as it was.
  for (const auto& range : ranges) {
    const auto pool_it = xmem_pools_.find(range.pool);
    if (pool_it == xmem_pools_.end()) {
      throw std::invalid_argument("XMemMapPhysicalPagesScatter received an unknown physical page pool");
    }
    if (range.pool_offset_bytes > pool_it->second->bytes ||
        range.bytes > pool_it->second->bytes - range.pool_offset_bytes) {
      throw std::out_of_range("XMemMapPhysicalPagesScatter range exceeds the committed physical pages");
    }
  }
  check_xmem_mapping_target_locked(destination.value, total);
  // One page-table entry per run: scatter is a tiling of the same table, never a copy or a heap.
  std::uint64_t cursor = destination.value;
  for (const auto& range : ranges) {
    const auto insert_at = std::find_if(xmem_mappings_.begin(), xmem_mappings_.end(),
                                        [&](const XmemMapping& m) { return m.base > cursor; });
    xmem_mappings_.insert(
        insert_at, XmemMapping{cursor, range.bytes, range.pool, range.pool_offset_bytes, 0ULL});
    cursor += range.bytes;
  }
}

void ScarlettRhiBridge::xmem_unmap_physical_pages(GuestCpuAddress destination, std::uint64_t bytes) {
  constexpr auto page = XmemPageGeometry::kPhysicalPageBytes;
  if (bytes == 0ULL || (bytes % page) != 0ULL) {
    throw std::invalid_argument("XMemUnmapPhysicalPages size must be a nonzero multiple of 64 KiB pages");
  }
  if ((destination.value % page) != 0ULL) {
    throw std::invalid_argument("XMemUnmapPhysicalPages destination must be 64 KiB page aligned");
  }
  if (destination.value > std::numeric_limits<std::uint64_t>::max() - bytes) {
    throw std::overflow_error("XMemUnmapPhysicalPages range overflows the guest address space");
  }
  const std::uint64_t end = destination.value + bytes;
  std::lock_guard lock(mutex_);
  // Validate full coverage before mutating so a rejected unmap leaves the page table untouched.
  std::uint64_t covered = 0ULL;
  for (const auto& mapping : xmem_mappings_) {
    const std::uint64_t mapping_end = mapping.base + mapping.bytes;
    if (mapping_end <= destination.value || mapping.base >= end) {
      continue;
    }
    if (mapping.base < destination.value || mapping_end > end) {
      throw std::invalid_argument("XMemUnmapPhysicalPages range must cover whole mapped ranges");
    }
    if (mapping.locked_bytes != 0ULL) {
      throw std::logic_error("XMemUnmapPhysicalPages requires releasing the page lock first");
    }
    covered += mapping.bytes;
  }
  if (covered != bytes) {
    throw std::invalid_argument("XMemUnmapPhysicalPages requires the range to be fully mapped");
  }
  xmem_mappings_.erase(std::remove_if(xmem_mappings_.begin(), xmem_mappings_.end(),
                                      [&](const XmemMapping& m) {
                                        return m.base >= destination.value &&
                                               m.base + m.bytes <= end;
                                      }),
                       xmem_mappings_.end());
  refresh_xmem_pool_locks_locked();
}

void ScarlettRhiBridge::resolve_xmem_segments_locked(GuestCpuAddress base, std::uint64_t bytes,
                                                     std::vector<XmemSegment>& out) const {
  if (bytes == 0ULL) {
    throw std::invalid_argument("Guest range for a mapped transfer must not be empty");
  }
  if (base.value > std::numeric_limits<std::uint64_t>::max() - bytes) {
    throw std::overflow_error("Guest range for a mapped transfer overflows the address space");
  }
  const std::uint64_t end = base.value + bytes;
  std::uint64_t cursor = base.value;
  while (cursor < end) {
    const XmemMapping* hit = nullptr;
    for (const auto& mapping : xmem_mappings_) {
      if (cursor >= mapping.base && cursor < mapping.base + mapping.bytes) {
        hit = &mapping;
        break;
      }
    }
    if (hit == nullptr) {
      throw std::invalid_argument("Guest range is not mapped to native physical pages");
    }
    const std::uint64_t take = std::min(hit->base + hit->bytes - cursor, end - cursor);
    out.push_back(XmemSegment{hit->pool, hit->pool_offset + (cursor - hit->base), take});
    cursor += take;
  }
}

void ScarlettRhiBridge::refresh_xmem_pool_locks_locked() {
  for (auto& entry : xmem_pools_) {
    entry.second->locked_bytes = 0ULL;
  }
  for (const auto& mapping : xmem_mappings_) {
    const auto it = xmem_pools_.find(mapping.pool);
    if (it != xmem_pools_.end()) {
      it->second->locked_bytes += mapping.locked_bytes;
    }
  }
  for (auto& entry : xmem_pools_) {
    // Pin under budget pressure: a locked pool's heap chunk becomes ineligible for Evict().
    host_device_.set_buffer_pinned(entry.second->device_buffer, entry.second->locked_bytes > 0ULL);
  }
}

void ScarlettRhiBridge::check_xmem_mapping_target_locked(std::uint64_t base, std::uint64_t bytes) const {
  bool inside_reservation = false;
  for (const auto& reservation : xmem_reservations_) {
    if (base >= reservation.base && base + bytes <= reservation.base + reservation.bytes) {
      inside_reservation = true;
      break;
    }
  }
  if (!inside_reservation) {
    throw std::invalid_argument("XMem mapping destination is not inside a reserved guest range");
  }
  const std::uint64_t end = base + bytes;
  for (const auto& mapping : xmem_mappings_) {
    if (base < mapping.base + mapping.bytes && mapping.base < end) {
      throw std::invalid_argument("XMem mapping overlaps an existing mapped range");
    }
  }
}

std::uint64_t ScarlettRhiBridge::xmem_arena_allocate_locked(std::uint64_t bytes, std::uint64_t alignment) {
  for (std::size_t i = 0; i < xmem_arena_free_.size(); ++i) {
    const XmemVaRange range = xmem_arena_free_[i];
    const std::uint64_t aligned = xmem_align_up(range.base, alignment);
    if (aligned < range.base) {
      continue;
    }
    const std::uint64_t pad = aligned - range.base;
    if (range.bytes < pad || range.bytes - pad < bytes) {
      continue;
    }
    const std::uint64_t range_end = range.base + range.bytes;
    const std::uint64_t allocation_end = aligned + bytes;
    xmem_arena_free_.erase(xmem_arena_free_.begin() + static_cast<std::ptrdiff_t>(i));
    if (pad > 0ULL) {
      xmem_arena_free_.push_back(XmemVaRange{range.base, pad});
    }
    if (allocation_end < range_end) {
      xmem_arena_free_.push_back(XmemVaRange{allocation_end, range_end - allocation_end});
    }
    return aligned;
  }
  throw std::bad_alloc();
}

void ScarlettRhiBridge::xmem_arena_release_locked(std::uint64_t base, std::uint64_t bytes) {
  xmem_arena_free_.push_back(XmemVaRange{base, bytes});
  std::sort(xmem_arena_free_.begin(), xmem_arena_free_.end(),
            [](const XmemVaRange& a, const XmemVaRange& b) { return a.base < b.base; });
  std::vector<XmemVaRange> merged;
  merged.reserve(xmem_arena_free_.size());
  for (const auto& range : xmem_arena_free_) {
    if (!merged.empty() && merged.back().base + merged.back().bytes == range.base) {
      merged.back().bytes += range.bytes;
    } else {
      merged.push_back(range);
    }
  }
  xmem_arena_free_ = std::move(merged);
}

void ScarlettRhiBridge::xmem_lock_pages(GuestCpuAddress base, std::uint64_t bytes) {
  if (bytes == 0ULL) {
    throw std::invalid_argument("XMem page lock requires a nonzero range");
  }
  if (base.value > std::numeric_limits<std::uint64_t>::max() - bytes) {
    throw std::overflow_error("XMem page lock range overflows the guest address space");
  }
  const std::uint64_t end = base.value + bytes;
  std::lock_guard lock(mutex_);
  std::uint64_t covered = 0ULL;
  for (const auto& mapping : xmem_mappings_) {
    const std::uint64_t mapping_end = mapping.base + mapping.bytes;
    if (mapping_end <= base.value || mapping.base >= end) {
      continue;
    }
    if (mapping.base < base.value || mapping_end > end) {
      throw std::invalid_argument("XMem page lock must cover whole mapped ranges");
    }
    covered += mapping.bytes;
  }
  if (covered != bytes) {
    throw std::invalid_argument("XMem page lock range is not fully mapped to native pages");
  }
  for (auto& mapping : xmem_mappings_) {
    const std::uint64_t mapping_end = mapping.base + mapping.bytes;
    if (mapping_end <= base.value || mapping.base >= end) {
      continue;
    }
    mapping.locked_bytes = mapping.bytes;
    const auto it = xmem_pools_.find(mapping.pool);
    if (it != xmem_pools_.end()) {
      host_device_.touch_resource(it->second->device_buffer);
    }
  }
  refresh_xmem_pool_locks_locked();
}

void ScarlettRhiBridge::xmem_unlock_pages(GuestCpuAddress base, std::uint64_t bytes) {
  if (bytes == 0ULL) {
    throw std::invalid_argument("XMem page unlock requires a nonzero range");
  }
  if (base.value > std::numeric_limits<std::uint64_t>::max() - bytes) {
    throw std::overflow_error("XMem page unlock range overflows the guest address space");
  }
  const std::uint64_t end = base.value + bytes;
  std::lock_guard lock(mutex_);
  for (auto& mapping : xmem_mappings_) {
    const std::uint64_t mapping_end = mapping.base + mapping.bytes;
    if (mapping_end <= base.value || mapping.base >= end) {
      continue;
    }
    mapping.locked_bytes = 0ULL;
  }
  refresh_xmem_pool_locks_locked();
}

void ScarlettRhiBridge::xmem_write_mapped(GuestCpuAddress destination, std::span<const std::byte> bytes) {
  std::lock_guard lock(mutex_);
  xmem_write_mapped_locked(destination, bytes);
}

/// Callers must already hold `mutex_`; keeps the tools transfer a single critical section.
void ScarlettRhiBridge::xmem_write_mapped_locked(GuestCpuAddress destination,
                                                 std::span<const std::byte> bytes) {
  if (bytes.empty()) {
    throw std::invalid_argument("A mapped guest write requires at least one byte");
  }
  std::vector<XmemSegment> segments;
  resolve_xmem_segments_locked(destination, static_cast<std::uint64_t>(bytes.size()), segments);
  // Slice each segment to fit the bounded staging ring so guest writes never need a committed
  // per-allocation staging buffer, even when one XMem range spans multiple guest pages.
  const auto device_stats = host_device_.memory_stats();
  const auto page_size = static_cast<std::size_t>(XmemPageGeometry::kPhysicalPageBytes);
  std::size_t slice_bytes = std::max<std::size_t>(page_size, device_stats.staging_ring_capacity_bytes / 2U);
  if (device_stats.staging_ring_capacity_bytes > 0U) {
    slice_bytes = std::min<std::size_t>(slice_bytes, device_stats.staging_ring_capacity_bytes);
  }
  std::size_t consumed = 0U;
  for (const auto& segment : segments) {
    const auto it = xmem_pools_.find(segment.pool);
    if (it == xmem_pools_.end()) {
      throw std::logic_error("Mapped range references a freed physical page pool");
    }
    std::uint64_t written = 0ULL;
    while (written < segment.bytes) {
      const auto slice = static_cast<std::size_t>(
          std::min<std::uint64_t>(static_cast<std::uint64_t>(slice_bytes), segment.bytes - written));
      host_device_.enqueue_upload(
          it->second->device_buffer,
          static_cast<std::size_t>(segment.pool_offset + written),
          bytes.subspan(consumed, slice));
      consumed += slice;
      written += static_cast<std::uint64_t>(slice);
    }
  }
  xmem_staged_upload_bytes_ += static_cast<std::uint64_t>(bytes.size());
}

std::vector<std::byte> ScarlettRhiBridge::xmem_read_mapped(GuestCpuAddress source, std::size_t bytes) {
  if (bytes == 0U) {
    throw std::invalid_argument("A mapped guest read requires at least one byte");
  }
  std::lock_guard lock(mutex_);
  std::vector<XmemSegment> segments;
  resolve_xmem_segments_locked(source, static_cast<std::uint64_t>(bytes), segments);
  std::vector<std::byte> out;
  out.reserve(bytes);
  for (const auto& segment : segments) {
    const auto it = xmem_pools_.find(segment.pool);
    if (it == xmem_pools_.end()) {
      throw std::logic_error("Mapped range references a freed physical page pool");
    }
    const auto part = host_device_.readback(it->second->device_buffer,
                                           static_cast<std::size_t>(segment.pool_offset),
                                           static_cast<std::size_t>(segment.bytes));
    out.insert(out.end(), part.begin(), part.end());
  }
  return out;
}

void ScarlettRhiBridge::xmem_flush_pages(GuestCpuAddress base, std::uint64_t bytes) {
  {
    std::lock_guard lock(mutex_);
    std::vector<XmemSegment> segments;
    resolve_xmem_segments_locked(base, bytes, segments);
    ++xmem_flush_count_;
  }
  // D3D12 exposes no scoped flush for the persistent upload ring, so a flush drains both queues.
  host_device_.wait_idle();
}

bool ScarlettRhiBridge::xmem_tools_memory_available() const {
  std::lock_guard lock(mutex_);
  return !xmem_tools_working_set_.empty();
}

std::uint64_t ScarlettRhiBridge::xmem_tools_working_set_bytes() const {
  std::lock_guard lock(mutex_);
  return static_cast<std::uint64_t>(xmem_tools_working_set_.size());
}

void ScarlettRhiBridge::xmem_fill_tools_memory(std::span<const std::byte> bytes) {
  std::lock_guard lock(mutex_);
  if (xmem_tools_working_set_.empty()) {
    throw std::logic_error(
        "Devkit tools memory is absent on a retail PC (gap G2): configure xmem_tools_working_set_bytes "
        "to model a tools working set instead of pretending the write landed");
  }
  if (bytes.empty()) {
    throw std::invalid_argument("A devkit tools write requires at least one byte");
  }
  if (bytes.size() > xmem_tools_working_set_.size()) {
    throw std::out_of_range("Devkit tools write exceeds the configured tools working set");
  }
  std::copy(bytes.begin(), bytes.end(), xmem_tools_working_set_.begin());
}

void ScarlettRhiBridge::xmem_transfer_tools_memory(GuestCpuAddress destination, std::uint64_t bytes) {
  // Verified tools transfer block from the title's `xmem.dll` call sites: at most 16 MiB per call.
  constexpr std::uint64_t kToolsTransferBlockBytes = 16ULL * 1024ULL * 1024ULL;
  if (bytes == 0ULL) {
    throw std::invalid_argument("XMemTransferMemory requires a nonzero transfer size");
  }
  if (bytes > kToolsTransferBlockBytes) {
    throw std::invalid_argument("XMemTransferMemory is limited to the verified 16 MiB tools block");
  }
  std::lock_guard lock(mutex_);
  if (xmem_tools_working_set_.empty()) {
    throw std::logic_error(
        "XMemTransferMemory requires a devkit tools working set (gap G2); a retail PC has none, so "
        "the bridge reports tools memory unavailable instead of faking a transfer");
  }
  if (bytes > static_cast<std::uint64_t>(xmem_tools_working_set_.size())) {
    throw std::out_of_range("XMemTransferMemory exceeds the configured tools working set");
  }
  // Same bounded staging ring and page table as every other guest write: no side channel, no copy.
  xmem_write_mapped_locked(destination, std::span<const std::byte>(xmem_tools_working_set_.data(),
                                                                 static_cast<std::size_t>(bytes)));
  xmem_tools_transferred_bytes_ += bytes;
}

GuestCpuAddress ScarlettRhiBridge::xmem_alloc(std::uint64_t bytes, std::uint64_t alignment) {
  constexpr auto page = XmemPageGeometry::kPhysicalPageBytes;
  if (bytes == 0ULL) {
    throw std::invalid_argument("XMemAlloc requires a nonzero allocation size");
  }
  if (alignment == 0ULL || (alignment & (alignment - 1ULL)) != 0ULL) {
    throw std::invalid_argument("XMemAlloc requires a power-of-two alignment");
  }
  if (bytes > std::numeric_limits<std::uint64_t>::max() - (page - 1ULL)) {
    throw std::overflow_error("XMemAlloc size overflows the committed page count");
  }
  const std::uint64_t mapped_bytes = xmem_align_up(bytes, page);
  // A mapping destination is 64 KiB granular, so the VA allocation honours the caller's alignment
  // raised to the physical page size rather than promising alignment the page table cannot keep.
  const std::uint64_t va_alignment = std::max<std::uint64_t>(alignment, page);
  {
    std::lock_guard lock(mutex_);
    if (xmem_arena_base_ == 0ULL) {
      throw std::logic_error(
          "XMemAlloc requires a configured guest arena (gap G3); the bridge does not invent guest "
          "address ranges");
    }
  }
  // Three steps, each rolled back on failure: native pool, arena VA (recorded as a committed
  // reservation so it is a legal mapping target), page-table mapping. A rejected allocation
  // therefore never leaves heap bytes or address space held.
  const std::uint32_t pool = xmem_allocate_physical_pages(mapped_bytes);
  std::uint64_t va = 0ULL;
  bool reservation_live = false;
  try {
    {
      std::lock_guard lock(mutex_);
      va = xmem_arena_allocate_locked(mapped_bytes, va_alignment);
      xmem_reservations_.push_back(
          XmemReservation{va, mapped_bytes, XmemPageFlags::Commit, true});
      reservation_live = true;
    }
    xmem_map_physical_pages(GuestCpuAddress{va}, pool, 0ULL, mapped_bytes);
  } catch (...) {
    try {
      xmem_free_physical_pages(pool);
    } catch (...) {  // rollback only; the original failure is what the caller must see
    }
    if (va != 0ULL) {
      std::lock_guard lock(mutex_);
      if (reservation_live) {
        xmem_reservations_.erase(
            std::remove_if(xmem_reservations_.begin(), xmem_reservations_.end(),
                           [&](const XmemReservation& r) { return r.arena_owned && r.base == va; }),
            xmem_reservations_.end());
      }
      xmem_arena_release_locked(va, mapped_bytes);
    }
    throw;
  }
  std::lock_guard lock(mutex_);
  xmem_crt_allocations_.emplace(va, XmemCrtAllocation{bytes, mapped_bytes, pool});
  xmem_crt_allocated_bytes_ += bytes;
  return GuestCpuAddress{va};
}

void ScarlettRhiBridge::xmem_free(GuestCpuAddress address) {
  XmemCrtAllocation record;
  {
    std::lock_guard lock(mutex_);
    const auto it = xmem_crt_allocations_.find(address.value);
    if (it == xmem_crt_allocations_.end()) {
      throw std::invalid_argument("XMemFree received an address that is not a live XMemAlloc allocation");
    }
    record = it->second;
  }
  // Release the page table, the native pool and the arena range in the only order the layer allows.
  xmem_unmap_physical_pages(address, record.mapped_bytes);
  xmem_free_physical_pages(record.pool);
  std::lock_guard lock(mutex_);
  xmem_crt_allocations_.erase(address.value);
  xmem_crt_allocated_bytes_ -= record.bytes;
  xmem_reservations_.erase(
      std::remove_if(xmem_reservations_.begin(), xmem_reservations_.end(),
                     [&](const XmemReservation& r) {
                       return r.arena_owned && r.base == address.value;
                     }),
      xmem_reservations_.end());
  xmem_arena_release_locked(address.value, record.mapped_bytes);
}

XmemWorkingSetStatistics ScarlettRhiBridge::xmem_working_set_statistics() const {
  const auto device_stats = host_device_.memory_stats();
  constexpr auto page = XmemPageGeometry::kPhysicalPageBytes;
  std::lock_guard lock(mutex_);
  XmemWorkingSetStatistics stats;
  stats.budget_bytes = device_stats.local_budget_bytes;
  stats.local_usage_bytes = device_stats.local_usage_bytes;
  stats.staging_ring_bytes = device_stats.staging_ring_capacity_bytes;
  stats.staging_used_bytes = device_stats.staging_ring_used_bytes;
  stats.staging_fallback_allocations = device_stats.staging_fallback_allocations;
  stats.copy_queue_submissions = device_stats.copy_queue_submissions;
  stats.eviction_count = device_stats.eviction_count;
  stats.promotion_count = device_stats.promotion_count;
  stats.staged_upload_bytes = xmem_staged_upload_bytes_;
  stats.flush_count = xmem_flush_count_;
  for (const auto& reservation : xmem_reservations_) {
    stats.reserved_virtual_bytes += reservation.bytes;
  }
  for (const auto& mapping : xmem_mappings_) {
    ++stats.mapped_range_count;
    stats.committed_virtual_bytes += mapping.bytes;
  }
  for (const auto& entry : xmem_pools_) {
    ++stats.pool_count;
    stats.physical_bytes += entry.second->bytes;
    stats.locked_bytes += entry.second->locked_bytes;
    const auto pages = static_cast<std::uint32_t>(entry.second->bytes / page);
    stats.physical_page_count += pages;
    if (host_device_.is_buffer_resident(entry.second->device_buffer)) {
      stats.resident_physical_bytes += entry.second->bytes;
      stats.resident_page_count += pages;
    } else {
      stats.evicted_physical_bytes += entry.second->bytes;
      stats.evicted_page_count += pages;
    }
  }
  stats.locked_page_count = static_cast<std::uint32_t>(stats.locked_bytes / page);
  stats.tools_available = !xmem_tools_working_set_.empty();
  stats.tools_working_set_bytes = static_cast<std::uint64_t>(xmem_tools_working_set_.size());
  stats.tools_transferred_bytes = xmem_tools_transferred_bytes_;
  stats.crt_allocated_bytes = xmem_crt_allocated_bytes_;
  stats.crt_allocation_count = static_cast<std::uint32_t>(xmem_crt_allocations_.size());
  return stats;
}

std::size_t ScarlettRhiBridge::xmem_trim_to_budget(std::uint64_t target_budget_bytes) {
  return host_device_.trim_vram_to_budget(target_budget_bytes);
}

}  // namespace project6::scarlett_abi

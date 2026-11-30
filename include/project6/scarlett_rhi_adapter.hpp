#pragma once

#include "project6/rhi.hpp"
#include "project6/shader_container.hpp"
#include "project6/xbox_texture_layout.hpp"

#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace project6::scarlett_abi {

/// Verified build identity constants for `game_scarlett_master.exe`.
struct ScarlettBuildConstants {
  static constexpr std::uint32_t kTimeDateStamp = 0x6af783d4U;
  static constexpr std::uint64_t kImageBase = 0x140000000ULL;
  static constexpr std::uint32_t kImageSize = 0x0b06d000U;
  static constexpr std::string_view kSha256 =
      "E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993";
};

/// Verified engine-level hook RVA table relative to `0x140000000`.
struct ScarlettHookRvaTable {
  static constexpr std::uint32_t kSubsystemInit = 0x19f4df0U;
  static constexpr std::uint32_t kDeviceInit = 0x2478440U;
  static constexpr std::uint32_t kRendererShutdown = 0x248b570U;
  static constexpr std::uint32_t kGpuPagePoolInit = 0x1e6c110U;
  static constexpr std::uint32_t kBufferCreate = 0x006dc20U;
  static constexpr std::uint32_t kTextureCreate = 0x193de10U;
  static constexpr std::uint32_t kTexDescToD3D12 = 0x4ecc940U;
  static constexpr std::uint32_t kCpuTileSubresources = 0x16f7100U;
  static constexpr std::uint32_t kSrvCreate = 0x501f530U;
  static constexpr std::uint32_t kRootSigLoadFromDxbc = 0x0fa09f0U;
  static constexpr std::uint32_t kGraphicsPsoCreate = 0x2479760U;
  static constexpr std::uint32_t kComputePsoCreate = 0x247fd30U;
  static constexpr std::uint32_t kShaderDecompressDce7 = 0x51189f0U;
  static constexpr std::uint32_t kDrawCtxFlush = 0x0032520U;
  static constexpr std::uint32_t kBarrierRequest = 0x4dbce00U;
  static constexpr std::uint32_t kGpuSubmitThread = 0x2481e90U;
  static constexpr std::uint32_t kPoolCpuBaseGlobal = 0x9E1DAC0U;
  static constexpr std::uint32_t kPoolCpuSpanGlobal = 0x9E1DAC8U;
  static constexpr std::uint32_t kPoolGpuBaseGlobal = 0x9E1DAD0U;
};

struct BuildIdentityProbe {
  std::uint32_t time_date_stamp = 0;
  std::uint64_t image_base = 0;
  std::uint32_t image_size = 0;
  std::string sha256_hex;
};

struct AdapterActivationOptions {
  // Must be enabled explicitly; keeps guest ABI paths opt-in per project contract.
  bool opt_in_enabled = false;
  BuildIdentityProbe build_identity;
  std::size_t max_cached_shaders = 4096U;
  std::size_t max_transfer_log_entries = 4096U;
  // Guest virtual-address arena owned by the bridge for CRT-style `XMemAlloc` and a null-base
  // `XMemVirtualAlloc`. Only address space lives here; every byte is committed through the single
  // native suballocator. Zero (the default) leaves the arena absent, so those paths signal
  // unavailable explicitly (gap G3) instead of inventing a guest address range.
  std::uint64_t xmem_arena_base = 0ULL;
  std::uint64_t xmem_arena_span = 0ULL;
  // Devkit tools working set modeled as an explicitly configured host buffer. A retail PC has no
  // tools partition, so zero (the default) reports tools memory unavailable (gap G2).
  std::uint64_t xmem_tools_working_set_bytes = 0ULL;
};

[[nodiscard]] bool verify_build_identity(const BuildIdentityProbe& probe) noexcept;

/// Strongly-typed address spaces preventing raw coercion across guest CPU, guest GPU, and host.
struct GuestCpuAddress {
  std::uint64_t value = 0;
  friend constexpr auto operator<=>(GuestCpuAddress, GuestCpuAddress) = default;
};

struct GuestGpuAddress {
  std::uint64_t value = 0;
  friend constexpr auto operator<=>(GuestGpuAddress, GuestGpuAddress) = default;
};

struct HostResourceId {
  std::uint64_t value = 0;
  friend constexpr auto operator<=>(HostResourceId, HostResourceId) = default;
};

struct ObservedBufferBinding {
  std::uint64_t object;
  std::uint64_t original_resource;
  GuestCpuAddress backing;
  GuestGpuAddress gpu_address;
};

/// Models RAGE's verified pool linear VA translation (`[0x9E1DAC0..+0x9E1DAC8] -> +0x9E1DAD0`).
struct GpuLinearPoolRange {
  GuestCpuAddress cpu_base{};
  std::uint64_t span_bytes = 0;
  GuestGpuAddress gpu_base{};

  [[nodiscard]] std::optional<GuestGpuAddress> translate_cpu_to_gpu(GuestCpuAddress cpu_va) const noexcept;
  [[nodiscard]] std::optional<GuestCpuAddress> translate_gpu_to_cpu(GuestGpuAddress gpu_va) const noexcept;
};

enum class TransferDirection : std::uint8_t {
  GuestToHost = 0,
  HostToGuest = 1,
  DeviceToDevice = 2,
};

enum class EngineResourceState : std::uint16_t {
  Common = 0,
  CopyDest = 1,
  CopySource = 2,
  ShaderResource = 3,
  RenderTarget = 4,
  UnorderedAccess = 5,
  DepthWrite = 6,
};

struct ConsoleFormatCompatibility {
  std::uint32_t console_dxgi = 0;
  std::optional<project6::rhi::TextureFormat> host_format;
  bool used_render_target_fallback = false;
  bool needs_cpu_format_conversion = false;
  bool needs_srv_typeless_view = false;
  bool needs_uav_twin_resource = false;
};

[[nodiscard]] ConsoleFormatCompatibility map_console_dxgi_format(std::uint32_t console_dxgi,
                                                                 bool wants_render_target = false,
                                                                 bool wants_uav = false) noexcept;

/// Decoded subset of RAGE's buffer creation fields (`0x006dc20`: `+0x08..+0x10`).
struct RawGrcBufferDesc {
  std::uint32_t element_count = 0;
  std::uint16_t element_stride = 0;
  std::uint16_t flags = 0;
  std::uint8_t pool_bits = 0;
  std::uint32_t backing_bytes = 0;
  std::uint32_t byte_size = 0;
};

[[nodiscard]] std::optional<RawGrcBufferDesc> decode_grc_buffer_desc(
    std::span<const std::byte> raw_bytes_from_0x08) noexcept;

/// Decoded 14-byte `grcTexture` core descriptor block (`tex+0x38..+0x45`, `0x4ecc940`).
struct RawGrcTextureDesc {
  std::uint16_t width = 0;
  std::uint16_t height = 0;
  std::uint16_t depth_or_array = 1;
  std::uint8_t dimension = 2;
  std::uint8_t dxgi_format = 28;
  std::uint8_t sample_mode_index = 0;
  std::uint8_t mip_levels = 1;
  std::uint8_t view_flags = 0;
  std::uint8_t residency_flags = 0;  // 0x10 = placed streaming, 0x08 = dynamic committed
  std::uint8_t usage_flags = 0;      // bit 0 = depth, bit 1 = UAV
  project6::xbox::SwizzleMode swizzle = project6::xbox::SwizzleMode::Sw4KBS;

  [[nodiscard]] bool is_placed_streaming() const noexcept { return (residency_flags & 0x10U) != 0U; }
  [[nodiscard]] bool is_dynamic() const noexcept { return (residency_flags & 0x08U) != 0U; }
  [[nodiscard]] bool wants_depth_stencil() const noexcept { return (usage_flags & 0x01U) != 0U; }
  [[nodiscard]] bool wants_uav() const noexcept { return (usage_flags & 0x02U) != 0U; }
};

[[nodiscard]] std::optional<RawGrcTextureDesc> decode_grc_texture_desc(
    std::span<const std::byte> raw_tex_desc_14b,
    project6::xbox::SwizzleMode swizzle_hint = project6::xbox::SwizzleMode::Sw4KBS) noexcept;

struct TransferRecord {
  TransferDirection direction = TransferDirection::GuestToHost;
  HostResourceId target{};
  std::uint32_t subresource = 0;
  std::size_t bytes = 0;
  std::uint64_t fence_value = 0;
};

struct TrackedResourceMetadata {
  HostResourceId id{};
  GuestCpuAddress guest_cpu{};
  std::optional<GuestGpuAddress> guest_gpu;
  std::optional<HostResourceId> depth_uav_twin;
  std::uint64_t byte_size = 0;
  EngineResourceState state = EngineResourceState::Common;
  bool is_texture = false;
  std::uint32_t first_resident_mip = 0;
  std::uint32_t mip_levels = 1;
  project6::rhi::TextureFormat host_format = project6::rhi::TextureFormat::Rgba8Unorm;
};

struct CachedShaderMetadata {
  std::uint64_t shader_key = 0;
  std::vector<std::byte> unpacked_container;
  project6::inspection::ShaderContainerInventory inventory;
};

/// Guest page geometry verified from the title's `xmem.dll` call sites: virtual ranges are
/// reserved on 4 KiB pages, while `XMemAllocatePhysicalPages` derives its page count from
/// `size >> 16`, i.e. 64 KiB physical pages.
struct XmemPageGeometry {
  static constexpr std::uint64_t kVirtualPageBytes = 4096ULL;
  static constexpr std::uint64_t kPhysicalPageBytes = 65536ULL;
};

/// Subset of the `XMemVirtualAlloc` allocation types the title uses (`MEM_RESERVE`/`MEM_COMMIT`).
enum class XmemPageFlags : std::uint32_t {
  None = 0,
  Reserve = 1U << 0,
  Commit = 1U << 1,
  LargePages = 1U << 2,
};

constexpr XmemPageFlags operator|(XmemPageFlags a, XmemPageFlags b) noexcept {
  return static_cast<XmemPageFlags>(static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
}

/// One contiguous committed page run of an `XMemMapPhysicalPagesScatter` request. Ranges tile the
/// destination guest range in call order at 64 KiB physical page granularity.
struct XmemScatterRange {
  std::uint32_t pool = 0;
  std::uint64_t pool_offset_bytes = 0;
  std::uint64_t bytes = 0;
};

/// Native working-set report for the adapted `XMemGetWorkingSetStatistics` path.
/// Byte fields are bytes; `*_page_count` fields count 64 KiB physical pages.
struct XmemWorkingSetStatistics {
  std::uint64_t reserved_virtual_bytes = 0;
  std::uint64_t committed_virtual_bytes = 0;
  std::uint64_t physical_bytes = 0;
  std::uint64_t resident_physical_bytes = 0;
  std::uint64_t evicted_physical_bytes = 0;
  std::uint64_t locked_bytes = 0;
  std::uint64_t budget_bytes = 0;
  std::uint64_t local_usage_bytes = 0;
  std::uint64_t staging_ring_bytes = 0;
  std::uint64_t staging_used_bytes = 0;
  std::uint64_t staged_upload_bytes = 0;
  std::uint64_t staging_fallback_allocations = 0;
  std::uint64_t copy_queue_submissions = 0;
  std::uint64_t eviction_count = 0;
  std::uint64_t promotion_count = 0;
  std::uint64_t flush_count = 0;
  std::uint32_t pool_count = 0;
  std::uint32_t physical_page_count = 0;
  std::uint32_t resident_page_count = 0;
  std::uint32_t evicted_page_count = 0;
  std::uint32_t mapped_range_count = 0;
  std::uint32_t locked_page_count = 0;
  bool tools_available = false;
  std::uint64_t tools_working_set_bytes = 0;
  std::uint64_t tools_transferred_bytes = 0;
  std::uint64_t crt_allocated_bytes = 0;
  std::uint32_t crt_allocation_count = 0;
};

/// Build-locked, opt-in ABI adapter bridging RAGE Scarlett objects onto `project6::rhi::Device`.
class ScarlettRhiBridge {
 public:
  explicit ScarlettRhiBridge(project6::rhi::Device& host_device, const AdapterActivationOptions& options);
  ~ScarlettRhiBridge();

  ScarlettRhiBridge(const ScarlettRhiBridge&) = delete;
  ScarlettRhiBridge& operator=(const ScarlettRhiBridge&) = delete;

  void set_linear_pool(const GpuLinearPoolRange& pool) noexcept;
  [[nodiscard]] GpuLinearPoolRange linear_pool() const noexcept;

  [[nodiscard]] std::optional<HostResourceId> find_by_guest_cpu(GuestCpuAddress cpu) const noexcept;
  [[nodiscard]] std::optional<HostResourceId> find_by_guest_gpu(GuestGpuAddress gpu) const noexcept;
  [[nodiscard]] std::optional<TrackedResourceMetadata> resource_info(HostResourceId id) const noexcept;

  [[nodiscard]] HostResourceId create_buffer_from_raw(std::span<const std::byte> raw_bytes_from_0x08,
                                                      GuestCpuAddress guest_cpu);

  // Register a host-verified original lifetime with a complete backing snapshot.
  // Addresses are opaque keys. This path uses the observed guest GPU address
  // directly and does not derive it from the guest CPU address.
  [[nodiscard]] std::optional<HostResourceId> create_observed_buffer(
      const ObservedBufferBinding& binding, std::span<const std::byte> initial_bytes,
      std::uint64_t* completed_copy_fence = nullptr);
  [[nodiscard]] std::optional<HostResourceId> find_observed_buffer(std::uint64_t object) const noexcept;
  bool retire_observed_buffer(HostResourceId expected, std::uint64_t object,
      std::uint64_t original_resource, GuestCpuAddress backing, std::uint64_t completion_fence);

  [[nodiscard]] HostResourceId create_texture2d_from_raw(
      std::span<const std::byte> raw_tex_desc_14b,
      GuestCpuAddress guest_cpu,
      project6::xbox::SwizzleMode swizzle = project6::xbox::SwizzleMode::Sw4KBS,
      std::uint32_t first_resident_mip = 0,
      bool render_target = false);

  /// Creates a D32Float depth-stencil target and allocates an explicit R32Uint UAV twin if requested (`[+0x45]&2`).
  [[nodiscard]] HostResourceId create_depth_stencil_from_raw(
      std::span<const std::byte> raw_tex_desc_14b,
      GuestCpuAddress guest_cpu,
      std::optional<GuestCpuAddress> twin_uav_cpu = std::nullopt);

  void upload_buffer(HostResourceId id, std::size_t offset, std::span<const std::byte> bytes);
  void upload_texture_raw(HostResourceId id, std::span<const std::byte> packed_bytes, std::uint32_t mip = 0);

  /// Detiles one Xbox subresource from guest streaming/tiled memory and uploads to the host RHI texture.
  void upload_tiled_texture_subresource(HostResourceId id,
                                        const RawGrcTextureDesc& guest_desc,
                                        std::uint32_t mip,
                                        std::span<const std::byte> guest_tiled_bytes);

  void clear_depth(HostResourceId depth_id, float depth = 1.0f);
  void sync_depth_uav_twin(HostResourceId depth_id);
  void reinterpret_view_copy(HostResourceId written_id,
                             HostResourceId read_id,
                             std::uint32_t source_mip = 0,
                             std::uint32_t destination_mip = 0);

  /// Queues a real D3D12 resource barrier transition, flushed either by flush_barriers() or prior to GPU ops.
  void transition_resource(HostResourceId id, EngineResourceState new_state);
  std::size_t flush_barriers();
  [[nodiscard]] std::size_t pending_barrier_count() const noexcept;

  /// Unpacks a runtime 0xDCE7 shader envelope (`0x086f8e0` / `0x51189f0`) and caches DXBC inventory in a bounded LRU.
  CachedShaderMetadata unpack_and_register_shader(std::uint64_t shader_key,
                                                  std::span<const std::byte> dce7_blob);
  [[nodiscard]] std::optional<CachedShaderMetadata> find_cached_shader(std::uint64_t shader_key) noexcept;
  [[nodiscard]] std::size_t shader_cache_size() const noexcept;

  /// Blits from a resident mip of source (auto-clamping `source_mip`) into destination render target.
  void blit_resident(HostResourceId source, HostResourceId destination, const project6::rhi::BlitOptions& opts = {});

  [[nodiscard]] std::vector<std::byte> readback_texture_mip(HostResourceId id, std::uint32_t mip = 0);
  [[nodiscard]] std::vector<std::byte> readback_buffer(HostResourceId id, std::size_t offset, std::size_t bytes);

  /// Issues a real root-SRV bind of a routed native buffer on the device's
  /// DIRECT command list and submits it. The fence covers that submission.
  bool bind_observed_buffer_srv(HostResourceId id, std::uint64_t* fence);

  /// Queues a resource for destruction only once GPU/queue progress passes `completion_fence` and its D3D12 fence.
  void schedule_retire(HostResourceId id, std::uint64_t completion_fence);
  std::size_t retire_completed_fences(std::uint64_t completed_fence);
  // Retire this exact generation once both DIRECT gates are observed complete.
  bool retire_completed_resource(HostResourceId id, std::uint64_t completed_fence);
  [[nodiscard]] std::size_t live_resource_count() const noexcept;
  [[nodiscard]] std::size_t pending_retirement_count() const noexcept;
  [[nodiscard]] std::vector<TransferRecord> transfer_log() const;

  // ---- XMem layer (RAGE unified-memory dependency adaptation) ----
  // Every operation below is served by the device's real memory manager: physical pages are
  // device buffers placed through `HeapSuballocator` chunks, CPU-visible writes go through the
  // bounded `UPLOAD` staging ring on the dedicated COPY queue, residency uses MakeResident/Evict,
  // and budget pressure uses `Device::trim_vram_to_budget`. No CPU shadow mirror is kept.

  /// Adapts `XMemVirtualAlloc`: reserves guest UMA virtual address space on 4 KiB boundaries.
  /// Returns the reservation base the caller must keep and pass back to `xmem_virtual_free`.
  /// A null base is served from the configured guest arena; without one it raises an explicit
  /// error (gap G3) instead of inventing an address range.
  [[nodiscard]] GuestCpuAddress xmem_virtual_alloc(GuestCpuAddress requested_base,
                                                   std::uint64_t bytes,
                                                   XmemPageFlags flags = XmemPageFlags::Reserve);
  /// Adapts `XMemVirtualFree`: releases a reservation. Live page mappings must be unmapped first.
  void xmem_virtual_free(GuestCpuAddress base, std::uint64_t bytes = 0ULL);

  /// Adapts `XMemAllocatePhysicalPages`: commits real natively backed 64 KiB pages and returns
  /// the pool handle the guest keeps for mapping. The pool is zero-filled through the staging ring.
  [[nodiscard]] std::uint32_t xmem_allocate_physical_pages(std::uint64_t bytes);
  /// Adapts `XMemFreePhysicalPages`: releases a pool. Pools with live mappings must be unmapped first.
  void xmem_free_physical_pages(std::uint32_t pool);

  /// Adapts `XMemMapPhysicalPages`: maps committed pages into a reserved guest range at 64 KiB granularity.
  void xmem_map_physical_pages(GuestCpuAddress destination, std::uint32_t pool,
                               std::uint64_t pool_offset_bytes, std::uint64_t bytes);
  /// Adapts `XMemUnmapPhysicalPages`: removes every mapping that the range fully covers.
  void xmem_unmap_physical_pages(GuestCpuAddress destination, std::uint64_t bytes);
  /// Adapts `XMemMapPhysicalPagesScatter`: tiles committed page runs from any pools into one
  /// destination range, using the same page table as single-range mapping (no copy, no extra heap).
  void xmem_map_physical_pages_scatter(GuestCpuAddress destination,
                                       std::span<const XmemScatterRange> ranges);

  /// Writes guest bytes into mapped pages through the bounded staging ring (COPY queue, fenced).
  void xmem_write_mapped(GuestCpuAddress destination, std::span<const std::byte> bytes);
  /// Reads mapped pages back after the device observes any outstanding copy of that resource.
  [[nodiscard]] std::vector<std::byte> xmem_read_mapped(GuestCpuAddress source, std::size_t bytes);

  /// Page-lock helpers: locked pools are pinned so budget trimming cannot evict their heap chunk.
  void xmem_lock_pages(GuestCpuAddress base, std::uint64_t bytes);
  void xmem_unlock_pages(GuestCpuAddress base, std::uint64_t bytes);
  /// Flushes staged CPU writes for a mapped range. D3D12 has no scoped flush for the persistent
  /// upload ring, so this waits for the device queues to drain and reports the flushed bytes.
  void xmem_flush_pages(GuestCpuAddress base, std::uint64_t bytes);

  /// Adapts `XMemIsToolsMemAvailable`: true only when a tools working set is configured.
  [[nodiscard]] bool xmem_tools_memory_available() const;
  /// Size of the configured devkit tools working set in bytes (0 when absent).
  [[nodiscard]] std::uint64_t xmem_tools_working_set_bytes() const;
  /// Models the tool/debugger side writing its working set (the only way bytes enter that buffer).
  void xmem_fill_tools_memory(std::span<const std::byte> bytes);
  /// Adapts `XMemTransferMemory`: moves a verified `<= 16 MiB` tools block into mapped guest pages
  /// through the bounded staging ring. Raises explicitly when no tools working set is configured.
  void xmem_transfer_tools_memory(GuestCpuAddress destination, std::uint64_t bytes);

  /// Adapts `XMemAlloc`: CRT-style aligned allocation served from the configured guest arena,
  /// committed through the single native suballocator and zero-filled via the staging ring.
  [[nodiscard]] GuestCpuAddress xmem_alloc(std::uint64_t bytes, std::uint64_t alignment = 16ULL);
  /// Adapts `XMemFree`: releases a CRT-style allocation and returns its arena range and heap block.
  void xmem_free(GuestCpuAddress address);

  /// Adapts `XMemGetWorkingSetStatistics` with live native counters instead of devkit tool figures.
  [[nodiscard]] XmemWorkingSetStatistics xmem_working_set_statistics() const;
  /// Drives `IDXGIAdapter3` budget pressure handling; returns the number of evicted pageables.
  std::size_t xmem_trim_to_budget(std::uint64_t target_budget_bytes = 0ULL);

 private:
  struct Entry {
    TrackedResourceMetadata meta;
    std::variant<project6::rhi::Device::Buffer, project6::rhi::Device::Texture2D> handle;
    std::uint64_t observed_object = 0;
    std::uint64_t observed_original_resource = 0;
  };
  struct PendingRetirement {
    std::uint64_t completion_fence = 0;
    std::uint64_t host_queue_fence = 0;
    Entry entry;
  };
  struct PendingBarrier {
    HostResourceId id{};
    EngineResourceState state = EngineResourceState::Common;
  };
  struct ShaderCacheEntry {
    CachedShaderMetadata metadata;
    std::list<std::uint64_t>::iterator lru_it;
  };
  struct XmemReservation {
    std::uint64_t base = 0;
    std::uint64_t bytes = 0;
    XmemPageFlags flags = XmemPageFlags::None;
    bool arena_owned = false;
  };
  struct XmemVaRange {
    std::uint64_t base = 0;
    std::uint64_t bytes = 0;
  };
  struct XmemCrtAllocation {
    std::uint64_t bytes = 0;         // bytes the guest asked for (statistics)
    std::uint64_t mapped_bytes = 0;  // 64 KiB-rounded bytes committed and mapped
    std::uint32_t pool = 0;
  };
  struct XmemPagePool {
    XmemPagePool(project6::rhi::Device::Buffer buffer, std::uint64_t bytes_in)
        : device_buffer(std::move(buffer)), bytes(bytes_in) {}
    project6::rhi::Device::Buffer device_buffer;
    std::uint64_t bytes = 0;
    std::uint64_t locked_bytes = 0;
  };
  struct XmemMapping {
    std::uint64_t base = 0;
    std::uint64_t bytes = 0;
    std::uint32_t pool = 0;
    std::uint64_t pool_offset = 0;
    std::uint64_t locked_bytes = 0;
  };
  struct XmemSegment {
    std::uint32_t pool = 0;
    std::uint64_t pool_offset = 0;
    std::uint64_t bytes = 0;
  };

  Entry& require_entry_locked(HostResourceId id);
  std::size_t flush_barriers_locked();
  void record_transfer_locked(TransferRecord rec);
  void schedule_retire_locked(HostResourceId id, std::uint64_t completion_fence);

  project6::rhi::Device& host_device_;
  mutable std::mutex mutex_;
  GpuLinearPoolRange pool_;
  std::size_t max_cached_shaders_ = 4096U;
  std::size_t max_transfer_log_entries_ = 4096U;
  std::uint64_t next_id_ = 1;
  std::uint64_t next_fence_ = 1;
  std::unordered_map<std::uint64_t, Entry> resources_;
  std::unordered_map<std::uint64_t, HostResourceId> cpu_index_;
  std::unordered_map<std::uint64_t, HostResourceId> gpu_index_;
  std::unordered_map<std::uint64_t, HostResourceId> observed_buffer_index_;
  std::list<std::uint64_t> shader_lru_;
  std::unordered_map<std::uint64_t, ShaderCacheEntry> shader_cache_;
  std::vector<PendingBarrier> pending_barriers_;
  std::vector<PendingRetirement> pending_retirements_;
  std::deque<TransferRecord> transfers_;

  void resolve_xmem_segments_locked(GuestCpuAddress base, std::uint64_t bytes,
                                    std::vector<XmemSegment>& out) const;
  void xmem_write_mapped_locked(GuestCpuAddress destination, std::span<const std::byte> bytes);
  void refresh_xmem_pool_locks_locked();
  void check_xmem_mapping_target_locked(std::uint64_t base, std::uint64_t bytes) const;
  [[nodiscard]] std::uint64_t xmem_arena_allocate_locked(std::uint64_t bytes, std::uint64_t alignment);
  void xmem_arena_release_locked(std::uint64_t base, std::uint64_t bytes);

  std::vector<XmemReservation> xmem_reservations_;
  std::unordered_map<std::uint32_t, std::unique_ptr<XmemPagePool>> xmem_pools_;
  std::vector<XmemMapping> xmem_mappings_;
  std::uint32_t next_xmem_pool_ = 1;
  std::uint64_t xmem_staged_upload_bytes_ = 0;
  std::uint64_t xmem_flush_count_ = 0;
  std::uint64_t xmem_arena_base_ = 0;
  std::uint64_t xmem_arena_span_ = 0;
  std::vector<XmemVaRange> xmem_arena_free_;
  std::unordered_map<std::uint64_t, XmemCrtAllocation> xmem_crt_allocations_;
  std::uint64_t xmem_crt_allocated_bytes_ = 0;
  std::vector<std::byte> xmem_tools_working_set_;
  std::uint64_t xmem_tools_transferred_bytes_ = 0;
};

}  // namespace project6::scarlett_abi

#pragma once

#include "project6/linear_texture.hpp"
#include "project6/pipeline_cache.hpp"
#include "project6/vram_manager.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

struct ID3D12Device;
struct ID3D12CommandQueue;
struct ID3D12GraphicsCommandList;
struct ID3D12Resource;

namespace project6::rhi {

namespace detail {
struct DeviceTestAccess;
}

/// A compatible native D3D12 device and queues supplied by a cooperating runtime.
///
/// Project 6 does not take ownership of the objects: it holds one COM reference for the lifetime of
/// the adopted `Device` and releases only that reference. The runtime must keep its own references
/// and must not destroy the device before the adopted `Device`. A null `copy_queue` asks Project 6
/// to create and own a COPY queue on the borrowed device.
///
/// Adoption validates the device's adapter LUID against DXGI, derives the adapter identity from the
/// device itself (never from a caller-supplied name), rejects a queue that belongs to a different
/// D3D12 device, requires DIRECT/COPY queue types, and probes both queues with a real submission.
/// `require_hardware` refuses a software adapter instead of silently falling back to WARP.
struct ExternalDeviceContract {
    ID3D12Device* device = nullptr;
    ID3D12CommandQueue* direct_queue = nullptr;
    ID3D12CommandQueue* copy_queue = nullptr;
    bool require_hardware = true;
};

enum class Adapter {
    Hardware,
    Warp,
};

struct AdapterInfo {
    std::wstring name;
    std::uint32_t vendor_id;
    std::uint32_t device_id;
    std::uint32_t subsystem_id;
    std::uint64_t luid;
    std::uint64_t dedicated_video_memory;
    bool is_uma = false;
    bool is_cache_coherent_uma = false;
    std::uint32_t wave_lane_count_min = 0;
    std::uint32_t wave_lane_count_max = 0;
    std::wstring canonical_name;
};

enum class ResourceState : std::uint8_t {
    Common = 0,
    CopyDest,
    CopySource,
    ShaderResource,
    UnorderedAccess,
    RenderTarget,
    DepthWrite,
    DepthRead,
};

struct LocalVideoMemory {
    std::uint64_t budget_bytes;
    std::uint64_t usage_bytes;
};

// How a buffer is bound on a caller-supplied command list. The caller asserts the root parameter is
// a root descriptor of this kind (not a descriptor table); Project 6 validates the index, the
// buffer, the offset, the GPU address and the device, but cannot inspect an arbitrary root
// signature. Unsupported combinations are rejected explicitly.
enum class ExternalRootBinding {
    ShaderResourceView,
    ConstantBufferView,
    UnorderedAccessView,
};

// Evidence for one recorded operation. `recorded` is not execution evidence; only `submit`
// produces a SubmissionReceipt with a real fence.
struct ExternalRecordReceipt {
    std::uint64_t command_list_id = 0;
    std::uint64_t resource_id = 0;
    std::uint32_t generation = 0;
    std::uint64_t gpu_address = 0;
    std::uint64_t bytes = 0;
    std::uint32_t root_parameter = 0;
    ExternalRootBinding binding = ExternalRootBinding::ShaderResourceView;
    bool recorded = false;
};

struct SubmissionResourceRef {
    std::uint64_t resource_id = 0;
    std::uint32_t generation = 0;
    std::uint64_t gpu_address = 0;
    std::uint64_t bytes = 0;
};

// A real ExecuteCommandLists receipt. It records which device, queue, command list and fence value
// carried the work, and which resources (by backend id and generation) the list referenced. It
// says nothing about whether a draw produced pixels; `Device::submission_complete` is the only
// completion signal.
struct SubmissionReceipt {
    std::uint64_t submission_id = 0;
    std::uint64_t device_luid = 0;
    std::string queue_identity;
    std::string queue_type;
    std::uint64_t command_list_id = 0;
    std::uint64_t fence_value = 0;
    std::vector<SubmissionResourceRef> resources;
    bool recorded = false;
    bool submitted = false;
};

struct DeviceOptions {
    std::size_t staging_ring_bytes = 16ULL * 1024ULL * 1024ULL;
    std::size_t heap_chunk_bytes = 16ULL * 1024ULL * 1024ULL;
    bool enable_heap_suballocation = true;
    std::uint64_t budget_override_bytes = 0ULL;
    // Native PSO cache. An empty path resolves to `%LOCALAPPDATA%\Project6\pipeline-cache\blit.pso`
    // at device creation; set the path to place it elsewhere. Disable to compile fresh every device
    // and never touch disk.
    std::string pipeline_cache_path;
    bool enable_pipeline_cache = true;
};

/// Configurable low-memory profile for constrained PC GPUs and system RAM.
/// Preserves texture validity via mip-tail residency, LRU eviction, and empty-chunk reclamation.
struct LowMemoryProfile {
    std::uint64_t vram_budget_bytes = 2600ULL * 1024ULL * 1024ULL;
    std::uint32_t vram_high_water_percent = 80U;
    std::uint64_t system_commit_high_water_bytes = 12288ULL * 1024ULL * 1024ULL;
    std::size_t heap_chunk_bytes = 8ULL * 1024ULL * 1024ULL;
    std::size_t staging_ring_bytes = 8ULL * 1024ULL * 1024ULL;
    std::uint32_t streaming_tail_max_dim = 128U;
    std::uint32_t min_streaming_mips = 4U;

    [[nodiscard]] static constexpr LowMemoryProfile rtx3050_4gb_16gb() noexcept {
        return LowMemoryProfile{};
    }

    [[nodiscard]] DeviceOptions to_device_options(bool enable_pipeline_cache = false) const noexcept {
        DeviceOptions opts{};
        opts.staging_ring_bytes = staging_ring_bytes;
        opts.heap_chunk_bytes = heap_chunk_bytes;
        opts.enable_heap_suballocation = true;
        opts.budget_override_bytes = vram_budget_bytes;
        opts.enable_pipeline_cache = enable_pipeline_cache;
        return opts;
    }
};

struct MemoryStats {
    std::uint64_t local_budget_bytes = 0;
    std::uint64_t local_usage_bytes = 0;
    std::size_t staging_ring_capacity_bytes = 0;
    std::size_t staging_ring_used_bytes = 0;
    std::uint64_t staging_ring_reused_allocations = 0;
    std::uint64_t staging_fallback_allocations = 0;
    std::uint64_t copy_queue_submissions = 0;
    std::uint64_t direct_queue_wait_on_copy_count = 0;
    std::uint64_t copy_queue_wait_on_direct_count = 0;
    std::size_t heap_chunk_count = 0;
    std::uint64_t heap_allocated_bytes = 0;
    std::uint64_t heap_capacity_bytes = 0;
    std::uint64_t heap_free_bytes = 0;
    std::uint64_t heap_largest_free_block_bytes = 0;
    std::size_t empty_heap_chunk_count = 0;
    std::uint64_t heap_reclaimed_bytes = 0;
    std::size_t heap_reclaimed_chunk_count = 0;
    std::size_t heap_pending_reclaim_chunk_count = 0;
    // Capacity/allocated/free per chunk size class, plus a `class_bytes == 0` entry for dedicated
    // oversized chunks. Each entry satisfies allocated + free == capacity.
    std::vector<HeapSizeClassStats> heap_size_classes;
    std::size_t placed_resource_count = 0;
    std::size_t resident_resource_count = 0;
    std::size_t evicted_resource_count = 0;
    std::size_t mip_clamped_texture_count = 0;
    // Mip streaming: textures whose high-resolution mips live in an evictable resource.
    std::size_t mip_streaming_texture_count = 0;
    std::size_t mip_evicted_texture_count = 0;
    std::uint64_t mip_reclaimed_bytes = 0;
    std::uint64_t mip_promotion_count = 0;
    std::uint64_t mip_clamped_blit_count = 0;
    // Mips submitted through stream_texture_mips and the bytes those submissions carried.
    std::uint64_t streamed_mip_count = 0;
    std::uint64_t streamed_bytes = 0;
    std::uint64_t eviction_count = 0;
    std::uint64_t promotion_count = 0;
    std::uint64_t direct_committed_allocations = 0;
    // Native descriptor pool: shader-visible descriptor memory the backend allocates from,
    // versions per texture, and recycles after the submission fence completes.
    std::size_t descriptor_pool_capacity = 0;
    std::size_t descriptor_pool_live = 0;
    std::size_t descriptor_pool_peak = 0;
    std::size_t descriptor_pool_pages = 0;
    std::uint64_t descriptor_pool_reuses = 0;
    std::uint64_t descriptor_updates = 0;
    std::uint64_t descriptor_reuses = 0;
    std::uint64_t descriptor_releases = 0;
    // Footprint measurement for the memory-budget baseline: process private commit and working set,
    // plus DXGI's non-local (shared system memory) budget and usage for this adapter.
    std::uint64_t process_private_bytes = 0;
    std::uint64_t process_working_set_bytes = 0;
    std::uint64_t nonlocal_budget_bytes = 0;
    std::uint64_t nonlocal_usage_bytes = 0;
};

/// Counters relative to the previous snapshot (or to the baseline set by
/// `reset_performance_baseline`). The first snapshot only establishes the baseline.
struct PerformanceSnapshot {
    std::uint64_t frame_index = 0;
    std::uint64_t frames_since_previous = 0;
    double elapsed_seconds_since_previous = 0.0;
    double frames_per_second = 0.0;
    std::uint64_t copy_submissions_since_previous = 0;
    std::uint64_t uploaded_bytes_since_previous = 0;
    std::uint64_t streamed_bytes_since_previous = 0;
    std::uint64_t evictions_since_previous = 0;
    std::uint64_t promotions_since_previous = 0;
    std::uint64_t heap_allocated_bytes = 0;
    std::uint64_t local_usage_bytes = 0;
    std::uint64_t local_budget_bytes = 0;
};

struct BlitGpuTiming {
    std::uint64_t draw_count;
    double total_milliseconds;
};

enum class TextureUsage {
    Sampled,
    RenderTarget,
    DepthStencil,
};

enum class TextureFormat {
    Rgba8Unorm,
    Rgba8Srgb,
    Rgba8Typeless,
    Bgra8Unorm,
    Bgra8Srgb,
    R8Unorm,
    R8Typeless,
    Rg8Unorm,
    Rg8Typeless,
    R16Float,
    Rg16Float,
    R32Float,
    R32Uint,
    R9G9B9E5SharedExp,
    D32Float,
    Rgba16Float,
    Rgba32Float,
    Bc1Unorm,
    Bc1Srgb,
    Bc1Typeless,
    Bc3Unorm,
    Bc3Srgb,
    Bc3Typeless,
    Bc4Unorm,
    Bc4Snorm,
    Bc4Typeless,
    Bc5Unorm,
    Bc5Snorm,
    Bc5Typeless,
    Bc6hUf16,
    Bc6hSf16,
    Bc6hTypeless,
    Bc7Unorm,
    Bc7Srgb,
    Bc7Typeless,
};

struct FormatSupport {
    bool sampled = false;
    bool render_target = false;
    bool depth_stencil = false;
    bool typed_uav = false;
};

struct TextureRegion2D {
    std::uint32_t x;
    std::uint32_t y;
    std::uint32_t width;
    std::uint32_t height;
};

enum class PresentStatus { Submitted, Occluded };

// The COPY queue's fence timeline as the host observed it. `submitted` is the
// value signalled by the most recent COPY submission; `completed` is the value
// the COPY fence had reached when this was read. They are separate pieces of
// evidence: a submission is not proof of completion.
struct CopyFenceObservation {
    std::uint64_t submitted = 0;
    std::uint64_t completed = 0;
};

/// Cross-queue synchronization evidence. The two queues have independent fence timelines; the wait
/// counters and values are recorded only when this backend actually inserted a GPU-side queue wait.
struct QueueSyncStats {
    std::uint64_t direct_waits_on_copy = 0;
    std::uint64_t copy_waits_on_direct = 0;
    std::uint64_t last_direct_wait_value = 0;
    std::uint64_t last_copy_wait_value = 0;
    std::uint64_t direct_submitted = 0;
    std::uint64_t direct_completed = 0;
    std::uint64_t copy_submitted = 0;
    std::uint64_t copy_completed = 0;
};

struct BlitOptions {
    std::array<float, 4> color_multiplier{1.0f, 1.0f, 1.0f, 1.0f};
    std::uint32_t source_mip = 0;
};

/// One mip of a streaming batch. `pixels` is copied into staging ring memory before the call returns.
struct TextureMipUpload {
    std::uint32_t mip = 0;
    std::span<const std::byte> pixels;
};

class Device;
class ExternalRecording;

class Device {
    struct State;

public:
    class Buffer {
    public:
        Buffer(Buffer&&) noexcept;
        Buffer& operator=(Buffer&&) noexcept;
        ~Buffer();

        [[nodiscard]] std::size_t size() const noexcept;
        // Backend identity for receipts and generation checks. Stable for the lifetime of the
        // allocation; a reused heap address gets a new resource id.
        [[nodiscard]] std::uint64_t resource_id() const noexcept;
        [[nodiscard]] std::uint32_t generation() const noexcept;
        // Native D3D12 GPU virtual address on the owning/adopted device (0 when empty).
        [[nodiscard]] std::uint64_t gpu_virtual_address() const noexcept;

    private:
        friend class Device;
        friend class ExternalRecording;
        friend struct detail::DeviceTestAccess;
        struct Resource;

        explicit Buffer(std::shared_ptr<Resource> resource);
        std::shared_ptr<Resource> resource_;
    };

    class Texture2D {
    public:
        Texture2D(Texture2D&&) noexcept;
        Texture2D& operator=(Texture2D&&) noexcept;
        ~Texture2D();

        [[nodiscard]] std::uint32_t mip_levels() const noexcept;
        // Most-detailed mips held in the high-resolution resource: 0 once that resource is evicted.
        [[nodiscard]] std::uint32_t resident_mip_count() const noexcept;
        [[nodiscard]] bool high_mips_resident() const noexcept;
        // Bytes the high-resolution resource occupies; 0 while it is evicted.
        [[nodiscard]] std::uint64_t high_mip_bytes() const noexcept;
        // Currently active native D3D12 resource (tail when streaming head is evicted, else primary).
        [[nodiscard]] ID3D12Resource* active_native_resource() const noexcept;
        // Mip offset of `active_native_resource()` relative to the full console mip chain (0 when full).
        [[nodiscard]] std::uint32_t active_mip_offset() const noexcept;
        // Mip count of `active_native_resource()`.
        [[nodiscard]] std::uint32_t active_mip_count() const noexcept;
        // Total currently resident VRAM bytes (head + tail).
        [[nodiscard]] std::uint64_t total_resident_bytes() const noexcept;

    private:
        friend class Device;
        friend struct detail::DeviceTestAccess;
        struct Resource;

        explicit Texture2D(std::unique_ptr<Resource> resource);
        std::unique_ptr<Resource> resource_;
    };

    class WindowSurface {
    public:
        WindowSurface(WindowSurface&&) noexcept;
        WindowSurface& operator=(WindowSurface&&) noexcept;
        ~WindowSurface();

    private:
        friend class Device;
        friend struct detail::DeviceTestAccess;
        struct Resource;

        explicit WindowSurface(std::unique_ptr<Resource> resource);
        std::unique_ptr<Resource> resource_;
    };

    /// A bounded GPU-visible buffer with one persistent CPU pointer, for engine memory that is
    /// rewritten every frame and cannot be re-staged through the ring on every write.
    ///
    /// An upload mapping is in the UPLOAD heap: the CPU writes through `data()` and the GPU reads
    /// the same bytes after the queue that consumes them is submitted. There is no copy and no GPU
    /// virtual address pretending to be a CPU pointer. Writes are recorded per range so a caller
    /// can upload only what changed; `flush` reports the coalesced dirty extent and the generation
    /// at which it was observed. A readback mapping is in the READBACK heap and is only valid to
    /// read after `Device::wait_fence`/`wait_idle` observed the copy that produced it.
    class MappedBuffer {
    public:
        MappedBuffer(MappedBuffer&&) noexcept;
        MappedBuffer& operator=(MappedBuffer&&) noexcept;
        ~MappedBuffer();

        [[nodiscard]] std::size_t size() const noexcept;
        /// The persistent CPU pointer. Never null for a live mapped buffer.
        [[nodiscard]] std::byte* data() const noexcept;
        [[nodiscard]] std::span<std::byte> bytes() const noexcept;
        [[nodiscard]] bool persistent_upload() const noexcept;
        /// Records that `[offset, offset + bytes)` was written by the CPU. Throws if the range
        /// exceeds the buffer; a zero-length range is a no-op.
        void mark_dirty(std::size_t offset, std::size_t bytes) const;
        void mark_all_dirty() const;
        /// Bytes whose writes are not yet reported as flushed.
        [[nodiscard]] std::size_t pending_dirty_bytes() const noexcept;
        [[nodiscard]] std::size_t lowest_dirty_offset() const noexcept;
        [[nodiscard]] std::size_t highest_dirty_offset() const noexcept;
        /// Observes the pending dirty ranges, clears them, and returns the new flush generation.
        /// D3D12 upload memory is already GPU-visible, so this is a bookkeeping barrier, not a
        /// copy; the caller must still order the write before the submission that reads it.
        [[nodiscard]] std::uint64_t flush() const;
        [[nodiscard]] std::uint64_t flush_generation() const noexcept;

    private:
        friend class Device;
        friend struct detail::DeviceTestAccess;
        struct Resource;

        explicit MappedBuffer(std::unique_ptr<Resource> resource);
        std::unique_ptr<Resource> resource_;
    };

    explicit Device(Adapter adapter = Adapter::Hardware);
    Device(Adapter adapter, std::span<const std::byte> initial_pipeline_cache);
    Device(Adapter adapter, const DeviceOptions& options,
           std::span<const std::byte> initial_pipeline_cache = {});
    ~Device();
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

    /// Adopts a compatible native device and queues instead of creating an internal one.
    /// Throws `std::invalid_argument` for a null device/queue, a queue owned by another device, a
    /// queue of the wrong type, a device whose adapter is not the requested kind, or a software
    /// adapter when hardware was required. Throws on a failed queue probe. No WARP fallback exists.
    [[nodiscard]] static Device adopt(Adapter expected_adapter, const ExternalDeviceContract& contract,
                                      const DeviceOptions& options = {},
                                      std::span<const std::byte> initial_pipeline_cache = {});
    [[nodiscard]] bool is_external_device() const noexcept;

    /// Starts a checked recording on a runtime-supplied command list. The list must be closed before
    /// `ExternalRecording::submit` and must belong to this device.
    [[nodiscard]] ExternalRecording create_external_recording(ID3D12GraphicsCommandList& list);
    /// Most recent executed submission, or a default receipt when none exists.
    [[nodiscard]] SubmissionReceipt last_submission_receipt() const;
    /// True only after the queue fence covering that submission actually reached its value.
    [[nodiscard]] bool submission_complete(std::uint64_t submission_id) const;
    /// Total external command-list submissions executed through this device.
    [[nodiscard]] std::uint64_t external_submission_count() const noexcept;
    /// Real cross-queue wait counts and the most recent fence values this backend waited on.
    [[nodiscard]] QueueSyncStats queue_sync_stats() const noexcept;

    [[nodiscard]] std::vector<std::byte> export_blit_pipeline_cache() const;
    [[nodiscard]] bool used_cached_blit_pipeline() const noexcept;
    // Load status, versioned key and hit/miss/rebuild accounting for the native PSO cache. Reports
    // the state observed when the blit pipeline was prepared (lazily, on the first blit or export).
    [[nodiscard]] PipelineCacheStats pipeline_cache_stats() const;

    [[nodiscard]] std::wstring adapter_name() const;
    [[nodiscard]] const AdapterInfo& adapter_info() const noexcept;
    [[nodiscard]] LocalVideoMemory local_video_memory() const;
    // Enables timestamp queries for subsequent blits on this device.
    void enable_blit_gpu_timing() const;
    // Waits for the queue and consumes the timestamps collected since the last call.
    [[nodiscard]] BlitGpuTiming take_blit_gpu_timing() const;

    // Process-wide D3D12 diagnostic mode. Enable before creating any device.
    static void enable_gpu_validation();
    // Wait for this device's queue and fail if the debug layer recorded an error.
    void check_gpu_validation() const;
    // Queries GetDeviceRemovedReason() and DRED auto-breadcrumbs / page-fault info when removed.
    [[nodiscard]] std::string capture_dred_diagnostics() const;
    [[nodiscard]] FormatSupport format_support(TextureFormat format) const;

    // Fresh buffers have unspecified contents until initialized by upload().
    [[nodiscard]] Buffer create_buffer(std::size_t bytes) const;

    // Persistent CPU visibility (engine dynamic buffers). One committed upload/readback resource,
    // one persistent map, no CPU shadow of GPU-local memory.
    [[nodiscard]] MappedBuffer create_mapped_upload_buffer(std::size_t bytes) const;
    [[nodiscard]] MappedBuffer create_mapped_readback_buffer(std::size_t bytes) const;
    // Reads a mapped upload buffer the way the GPU sees it: staged through a READBACK copy on the
    // dedicated COPY queue and waited on. A mapped readback buffer is read in place after a drain.
    [[nodiscard]] std::vector<std::byte> readback(
        const MappedBuffer& source, std::size_t offset, std::size_t bytes) const;

    // Synchronous transfers block the caller only for their own copy fence;
    // enqueue_upload submits asynchronously on the dedicated D3D12 COPY queue using the staging ring.
    void upload(const Buffer& destination, std::size_t offset, std::span<const std::byte> bytes) const;
    // Synchronous upload with the exact COPY fence for this operation.
    [[nodiscard]] std::uint64_t upload_with_copy_fence(const Buffer& destination, std::size_t offset,
                                                       std::span<const std::byte> bytes) const;
    void enqueue_upload(const Buffer& destination, std::size_t offset, std::span<const std::byte> bytes) const;
    [[nodiscard]] std::vector<std::byte> readback(
        const Buffer& source, std::size_t offset, std::size_t bytes) const;

    // BC1 needs a block-aligned base extent and sampled usage.
    // Packed uploads and readbacks use texel rows or BC1 block rows, respectively.
    [[nodiscard]] Texture2D create_texture2d(std::uint32_t width, std::uint32_t height, TextureFormat format,
                                             TextureUsage usage = TextureUsage::Sampled,
                                             std::uint32_t mip_levels = 1,
                                             std::uint32_t d3d12_initial_state = 0U) const;
    [[nodiscard]] Texture2D create_rgba8_texture(
        std::uint32_t width, std::uint32_t height, TextureUsage usage = TextureUsage::Sampled) const;
    // A sampled texture split in two placed resources: mips [0, resident_mips) in the
    // high-resolution resource and the remaining mips in a small always-resident tail. The tail keeps
    // the texture sampleable after the high-resolution resource is evicted, so eviction returns real
    // VRAM instead of only clamping the SRV. `resident_mips` must be at least 1 and leave a tail
    // (pass 0 for `mip_levels` to use the whole chain for the base extent).
    [[nodiscard]] Texture2D create_streaming_texture2d(std::uint32_t width, std::uint32_t height,
                                                       TextureFormat format,
                                                       std::uint32_t resident_mips,
                                                       std::uint32_t mip_levels = 0,
                                                       std::uint32_t d3d12_initial_state = 0U) const;
    // Creates a split sampled texture with only the tail allocated initially.
    [[nodiscard]] Texture2D create_streaming_texture2d_tail(
        std::uint32_t width, std::uint32_t height, TextureFormat format,
        std::uint32_t head_mips, std::uint32_t mip_levels,
        std::uint32_t d3d12_initial_state = 0U) const;
    // Switches subsequent draws to the resident tail and returns the high-resolution bytes
    // scheduled for release. The allocation remains in heap_allocated_bytes until both
    // last-use fences complete. Throws for a non-streaming texture or an already evicted head.
    [[nodiscard]] std::uint64_t evict_texture_mips(const Texture2D& texture) const;
    // Reallocates the high-resolution resource with undefined contents; the caller re-uploads the
    // evicted mips (a streaming path does that as the high mips come back into view). Returns the
    // bytes allocated. Throws when the high mips are already resident.
    [[nodiscard]] std::uint64_t promote_texture_mips(const Texture2D& texture) const;
    // Streams tightly packed mips through the dedicated COPY queue as one batch. An evicted
    // streaming texture is promoted first, so the high-resolution resource exists before the copies
    // are recorded. Every payload is copied into the staging ring before the call returns. Returns
    // the COPY-queue fence covering the batch (0 for an empty batch); draws and readbacks that touch
    // the texture already wait for it, and `wait_copy_fence` observes it explicitly.
    [[nodiscard]] std::uint64_t stream_texture_mips(
        const Texture2D& texture, std::span<const TextureMipUpload> mips) const;
    // Waits for a COPY-queue fence value without draining the direct queue.
    void wait_copy_fence(std::uint64_t value) const;
    void upload(const Texture2D& destination, std::span<const std::byte> pixels, std::uint32_t mip = 0) const;
    void upload(const Texture2D& destination, const LinearRgba8View& pixels) const;
    void enqueue_upload(const Texture2D& destination, std::span<const std::byte> pixels, std::uint32_t mip = 0) const;
    // Copies the CPU rows into retained staging ring memory, then submits on COPY queue without waiting.
    // Later draws and readbacks on this device synchronize only when touching this resource.
    void enqueue_upload(const Texture2D& destination, const LinearRgba8View& pixels) const;
    [[nodiscard]] std::vector<std::byte> readback(const Texture2D& source, std::uint32_t mip = 0) const;

    // Copy a region synchronously between distinct subresources of the same format.
    // Coordinates are in texels. BC1 regions use the block-rounded mip extents.
    void copy_texture_region(const Texture2D& source, TextureRegion2D region, const Texture2D& destination,
                             std::uint32_t destination_x, std::uint32_t destination_y,
                             std::uint32_t source_mip = 0, std::uint32_t destination_mip = 0) const;
    // GPU-buffer-mediated bitcast copy between distinct single-block textures of matching byte size per texel.
    void copy_reinterpret(const Texture2D& source, const Texture2D& destination,
                          std::uint32_t source_mip = 0, std::uint32_t destination_mip = 0) const;
    void clear_depth(const Texture2D& depth_target, float depth = 1.0f) const;

    // Enqueue a shader blit from RGBA8 or BC1 UNORM to a distinct, equally sized RGBA8
    // UNORM render target. Later transfers on this device observe the result.
    void blit(const Texture2D& source, const Texture2D& destination, const BlitOptions& options = {}) const;

    // Wrap a live Windows HWND with a fixed-size flip swap chain. Create and present on its window thread.
    [[nodiscard]] WindowSurface create_window_surface(void* hwnd, std::uint32_t width, std::uint32_t height) const;
    // Draw a same-size RGBA8 UNORM texture to the current back buffer and present it.
    [[nodiscard]] PresentStatus present(const WindowSurface& surface, const Texture2D& source,
                                       std::uint32_t sync_interval = 1) const;
    [[nodiscard]] std::uint64_t current_fence() const noexcept;
    [[nodiscard]] std::uint64_t completed_fence() const;
    [[nodiscard]] CopyFenceObservation copy_fence_observation() const noexcept;
    void wait_fence(std::uint64_t value) const;

    // Inserts a real GPU-side DIRECT-queue Wait on the buffer's pending COPY fence if still
    // in flight, returning the COPY fence waited on (0 when already complete or no pending copy).
    [[nodiscard]] std::uint64_t ensure_buffer_copy_synced_for_direct(const Buffer& buffer) const;

    // Signals the adopted/owned DIRECT queue fence after an external engine ExecuteCommandLists
    // that consumed `buffer`, updating `buffer`'s retirement fence so it stays alive until GPU
    // completion. Returns the real signalled DIRECT fence value.
    [[nodiscard]] std::uint64_t signal_external_direct_submission(const Buffer& buffer) const;

    static constexpr std::uint32_t kAllMips = 0xFFFFFFFFU;
    struct TextureBarrier {
        const Texture2D* texture = nullptr;
        ResourceState state = ResourceState::Common;
        std::uint32_t mip = kAllMips;
    };
    struct BufferBarrier {
        const Buffer* buffer = nullptr;
        ResourceState state = ResourceState::Common;
    };
    void transition_texture(const Texture2D& texture, ResourceState new_state, std::uint32_t mip = kAllMips) const;
    void transition_buffer(const Buffer& buffer, ResourceState new_state) const;
    void transition_barriers(std::span<const TextureBarrier> textures,
                             std::span<const BufferBarrier> buffers = {}) const;

    // Records a real native bind of `buffer` as graphics root SRV 0 on a DIRECT
    // command list and submits it. This is a genuine D3D12 submission, not a
    // bookkeeping event; the returned fence covers the command list. It is used
    // by the cooperative host to prove the Project 6 buffer reached a native
    // command list. Throws on a backend or device failure.
    [[nodiscard]] std::uint64_t bind_buffer_srv(const Buffer& buffer) const;

    void advance_frame() const;
    void set_vram_budget_override(std::uint64_t bytes) const;
    std::size_t trim_vram_to_budget(std::uint64_t target_budget_bytes = 0ULL) const;
    // Returns empty heap chunks whose GPU work provably completed to the driver. A chunk whose
    // quiescence proof (the last submitted sequence of both queues when it emptied) has not been
    // reached stays reserved. Returns the number of reclaimed chunks.
    std::size_t reclaim_empty_heap_chunks() const;
    void touch_resource(const Texture2D& texture) const;
    void touch_resource(const Buffer& buffer) const;
    void set_texture_pinned(const Texture2D& texture, bool pinned) const;
    void set_buffer_pinned(const Buffer& buffer, bool pinned) const;
    [[nodiscard]] bool is_buffer_resident(const Buffer& buffer) const;
    void set_texture_first_resident_mip(const Texture2D& texture, std::uint32_t mip) const;
    [[nodiscard]] std::uint32_t texture_first_resident_mip(const Texture2D& texture) const;
    [[nodiscard]] bool is_texture_resident(const Texture2D& texture) const;
    [[nodiscard]] MemoryStats memory_stats() const;
    // CPU-side monitoring: transfer churn and residency activity since the previous call, plus the
    // frame rate implied by `advance_frame`. The first call establishes a baseline and reports zero
    // deltas. This is instrumentation, not a GPU timer; use enable_blit_gpu_timing for GPU intervals.
    [[nodiscard]] PerformanceSnapshot performance_snapshot() const;
    void reset_performance_baseline() const;

    void wait_idle() const;

private:
    friend class ExternalRecording;
    friend struct detail::DeviceTestAccess;
    explicit Device(std::shared_ptr<State> state) noexcept;
    [[nodiscard]] const Buffer::Resource& check_range(
        const Buffer& buffer, std::size_t offset, std::size_t bytes) const;
    [[nodiscard]] const Texture2D::Resource& check_texture(const Texture2D& texture) const;
    [[nodiscard]] Texture2D::Resource& check_texture_mutable(const Texture2D& texture) const;
    // Schedules fence-guarded retirement of one streaming texture's high-resolution resource and
    // switches subsequent draws to the resident tail; caller has validated the state.
    std::uint64_t evict_streaming_head(Texture2D::Resource& texture) const;
    // Evicts unpinned streaming textures, coldest first, until tracked VRAM is under 85% of the
    // effective budget. Returns the number of high-resolution resources released.
    std::size_t evict_streaming_mips_for_budget(std::uint64_t target_budget_bytes) const;
    [[nodiscard]] Texture2D create_texture2d_impl(std::uint32_t width, std::uint32_t height,
                                                  TextureFormat format, TextureUsage usage,
                                                  std::uint32_t mip_levels,
                                                  std::uint32_t head_mips,
                                                  std::uint32_t d3d12_initial_state = 0U,
                                                  bool allocate_head = true) const;
    std::uint64_t upload_buffer_range(const Buffer& destination, std::size_t offset,
                             std::span<const std::byte> bytes, bool synchronous) const;
    void upload_texture(const Texture2D::Resource& texture, const LinearRgba8View& pixels, bool synchronous) const;
    // Returns the COPY-queue fence that covers the upload (0 for a synchronous upload).
    std::uint64_t upload_texture_rows(const Texture2D::Resource& texture, const std::byte* pixels,
                                      std::size_t pitch, bool synchronous,
                                      std::uint32_t mip) const;

    std::shared_ptr<State> state_;
};

/// Checks and records Project 6 buffer bindings onto a command list supplied by a cooperating
/// runtime. The list must belong to the adopted/owned D3D12 device and must be closed before
/// `submit`. Recorded resources are retained (including their heap allocations) until the
/// submission fence completes, even if the caller releases its Buffer first. An abandoned recording
/// drops that protection, so the caller must not execute a list it abandons.
class ExternalRecording {
public:
    ExternalRecording(ExternalRecording&&) noexcept;
    ExternalRecording& operator=(ExternalRecording&&) noexcept;
    ~ExternalRecording();
    ExternalRecording(const ExternalRecording&) = delete;
    ExternalRecording& operator=(const ExternalRecording&) = delete;

    [[nodiscard]] ExternalRecordReceipt bind_buffer_srv(const Device::Buffer& buffer,
                                                        std::uint32_t root_parameter);
    [[nodiscard]] ExternalRecordReceipt bind_buffer_cbv(const Device::Buffer& buffer,
                                                        std::uint32_t root_parameter,
                                                        std::uint64_t offset = 0,
                                                        std::uint64_t bytes = 0);
    [[nodiscard]] ExternalRecordReceipt bind_buffer_uav(const Device::Buffer& buffer,
                                                        std::uint32_t root_parameter,
                                                        std::uint64_t offset = 0,
                                                        std::uint64_t bytes = 0);

    /// Executes the list on the Device's DIRECT queue, signals its fence and returns the receipt.
    /// Throws if the list belongs to another device or the recording was already submitted.
    [[nodiscard]] SubmissionReceipt submit();

    /// Drops the pending recording without executing it. The caller must not execute the list.
    void abandon() noexcept;
    [[nodiscard]] bool submitted() const noexcept;
    [[nodiscard]] std::uint64_t command_list_id() const noexcept;

private:
    friend class Device;
    struct RecordingState;
    explicit ExternalRecording(std::shared_ptr<RecordingState> state) noexcept;
    [[nodiscard]] ExternalRecordReceipt record_buffer(const Device::Buffer& buffer,
                                                      ExternalRootBinding binding,
                                                      std::uint32_t root_parameter,
                                                      std::uint64_t offset, std::uint64_t bytes);
    std::shared_ptr<RecordingState> state_;
};

namespace detail {

struct DeviceTestAccess {
    static void mark_head_fence_unknown(const Device& device, const Device::Texture2D& texture);
    [[nodiscard]] static std::size_t pending_deferred_reclamations(const Device& device);
};

} // namespace detail

} // namespace project6::rhi

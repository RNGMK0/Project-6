#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

namespace project6::rhi {

enum class HeapKind : std::uint8_t {
    Buffers = 0,
    NonRtDsTextures = 1,
    RtDsTextures = 2,
};

struct StagingAllocation {
    std::size_t offset = 0;
    std::size_t size = 0;
    std::uint64_t fence_value = 0;
};

/// Bounded circular staging ring supporting fence-based reclamation and aligned contiguous slicing.
class BoundedStagingRing {
public:
    explicit BoundedStagingRing(std::size_t capacity_bytes);

    [[nodiscard]] std::optional<StagingAllocation> try_reserve(
        std::size_t size_bytes, std::size_t alignment, std::uint64_t fence_value, std::uint64_t completed_fence);

    void update_last_fence(std::uint64_t old_fence, std::uint64_t new_fence);
    void cancel_last(std::uint64_t fence_value);
    std::size_t retire(std::uint64_t completed_fence);
    [[nodiscard]] std::optional<std::uint64_t> oldest_fence() const noexcept;

    [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] std::size_t used_bytes() const noexcept;
    [[nodiscard]] std::uint64_t reused_allocations() const noexcept;

private:
    void retire_locked(std::uint64_t completed_fence);

    std::size_t capacity_ = 0;
    mutable std::mutex mutex_;
    std::deque<StagingAllocation> live_;
    std::size_t head_ = 0;
    std::size_t tail_ = 0;
    std::size_t used_bytes_ = 0;
    std::uint64_t allocations_ = 0;
};

struct SuballocationBlock {
    std::uint32_t heap_index = 0;
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    bool is_valid() const noexcept { return size > 0; }
};

/// One capacity class of backend heap chunks. `class_bytes == 0` aggregates dedicated chunks that
/// were sized to a single request larger than the largest class.
struct HeapSizeClassStats {
    std::uint64_t class_bytes = 0;
    std::size_t chunk_count = 0;
    std::uint64_t capacity_bytes = 0;
    std::uint64_t allocated_bytes = 0;
    std::uint64_t free_bytes = 0;
};

/// Result of returning a block. `chunk_became_empty` is the only moment a chunk can acquire a
/// quiescence proof, so the caller must attach one when it is set.
struct HeapFreeResult {
    bool chunk_became_empty = false;
    std::uint32_t heap_index = 0;
};

/// Coalescing free-list suballocator over fixed/dynamic VRAM heap chunks per HeapKind.
///
/// Placement is address-ordered best-fit: the smallest free range that can hold the aligned
/// request wins, with the lowest address breaking ties. That keeps large free ranges intact for
/// the multi-megabyte textures RAGE streams, instead of fragmenting them with first-fit.
class HeapSuballocator {
public:
    explicit HeapSuballocator(std::uint64_t default_chunk_bytes = 16ULL * 1024ULL * 1024ULL);

    /// Registers a newly created backend heap chunk of size `bytes` and returns its `heap_index`.
    /// Throws when the chunk index space is exhausted instead of silently wrapping.
    std::uint32_t add_chunk(HeapKind kind, std::uint64_t bytes);

    /// Tries to allocate an aligned block from an existing resident chunk of matching `kind`.
    [[nodiscard]] std::optional<SuballocationBlock> try_allocate(
        HeapKind kind, std::uint64_t size, std::uint64_t alignment);

    /// Returns a block to its chunk and coalesces it with its neighbours.
    /// `std::logic_error` is thrown for a heap index or range that cannot belong to a live
    /// allocation, for accounting that does not cover the block, and for a range that overlaps an
    /// already-free range (a double free or use-after-free). Silent acceptance of those would
    /// hand the same bytes to two live resources.
    HeapFreeResult free(const SuballocationBlock& block);
    void set_chunk_resident(std::uint32_t heap_index, bool resident);

    [[nodiscard]] std::uint64_t default_chunk_bytes() const noexcept { return default_chunk_bytes_; }
    [[nodiscard]] std::uint64_t chunk_used_bytes(std::uint32_t heap_index) const noexcept;
    [[nodiscard]] bool chunk_resident(std::uint32_t heap_index) const noexcept;
    [[nodiscard]] std::size_t chunk_count() const noexcept;
    [[nodiscard]] std::size_t live_allocation_count() const noexcept;
    [[nodiscard]] std::uint64_t total_allocated_bytes() const noexcept;
    [[nodiscard]] std::uint64_t total_chunk_bytes() const noexcept;
    [[nodiscard]] std::uint64_t chunk_free_bytes(std::uint32_t heap_index) const noexcept;
    [[nodiscard]] std::uint64_t chunk_largest_free_bytes(std::uint32_t heap_index) const noexcept;
    [[nodiscard]] std::uint64_t total_free_bytes() const noexcept;
    [[nodiscard]] std::uint64_t largest_free_block_bytes() const noexcept;
    /// Chunks with no live allocation. They stay reserved, but they are the first candidates for
    /// recycling once the backend can prove that no resource still points into them.
    [[nodiscard]] std::size_t empty_chunk_count() const noexcept;

    // ---- Size classes and empty-chunk reclamation ----

    static constexpr std::size_t kSizeClassCount = 4;

    /// Capacity for a new chunk serving `request` bytes at `alignment`: the smallest class that can
    /// hold the aligned request, or a dedicated chunk rounded up to the placement alignment when the
    /// request exceeds the largest class. Returns 0 when the size cannot be represented.
    /// A small allocation therefore reserves a small chunk instead of the whole default chunk.
    [[nodiscard]] std::uint64_t suggest_chunk_bytes(std::uint64_t request, std::uint64_t alignment) const noexcept;
    [[nodiscard]] std::uint64_t size_class_bytes(std::uint32_t heap_index) const noexcept;
    [[nodiscard]] std::array<std::uint64_t, kSizeClassCount> size_classes() const noexcept { return classes_; }

    /// Attaches the queue-wide quiescence proof for an empty chunk: both values are the last
    /// submitted fence values of their queues at the moment the chunk became empty, so "completed
    /// >= proof" covers every submission that could possibly reference the chunk, not just the
    /// last resource that happened to live in it. Ignored for a retired or non-empty chunk.
    void set_chunk_quiescence(std::uint32_t heap_index, std::uint64_t direct_fence, std::uint64_t copy_fence);

    /// Chunks that are empty and whose quiescence proof both queues have completed past.
    [[nodiscard]] std::vector<std::uint32_t> reclaimable_chunks(
        std::uint64_t completed_direct, std::uint64_t completed_copy) const;

    /// Retires a chunk: its capacity and free space drop to zero, the slot keeps its index so live
    /// blocks never shift, and the capacity is reported as reclaimed. Throws when the chunk still
    /// has a live allocation; returns 0 for an already-retired chunk.
    std::uint64_t retire_chunk(std::uint32_t heap_index);

    [[nodiscard]] std::uint64_t total_reclaimed_bytes() const noexcept;
    [[nodiscard]] std::size_t reclaimed_chunk_count() const noexcept;
    /// Empty chunks that are still waiting for their quiescence proof to complete.
    [[nodiscard]] std::size_t pending_reclaim_chunk_count() const noexcept;
    /// Per-size-class capacity/allocated/free totals over live chunks, one entry per class plus a
    /// `class_bytes == 0` entry when a dedicated chunk exists. Every entry satisfies
    /// `allocated_bytes + free_bytes == capacity_bytes`.
    [[nodiscard]] std::vector<HeapSizeClassStats> size_class_stats() const;

private:
    struct FreeRange {
        std::uint64_t offset = 0;
        std::uint64_t size = 0;
    };
    struct Chunk {
        HeapKind kind = HeapKind::Buffers;
        std::uint64_t capacity = 0;
        std::uint64_t allocated_bytes = 0;
        std::size_t live_allocations = 0;
        bool resident = true;
        std::vector<FreeRange> free_list;
        std::uint64_t class_bytes = 0;  // 0 for a dedicated oversized chunk
        std::uint64_t quiescence_direct = 0;
        std::uint64_t quiescence_copy = 0;
        bool quiescence_known = false;
        bool retired = false;
    };

    std::uint64_t default_chunk_bytes_ = 0;
    std::array<std::uint64_t, kSizeClassCount> classes_{};
    std::uint64_t reclaimed_bytes_ = 0;
    std::size_t reclaimed_chunks_ = 0;
    mutable std::mutex mutex_;
    std::vector<Chunk> chunks_;
};

struct ResidencyEntry {
    std::uint64_t handle = 0;
    std::uint32_t heap_index = 0;  // UINT32_MAX if standalone committed resource
    HeapKind kind = HeapKind::NonRtDsTextures;
    std::uint64_t byte_size = 0;
    std::uint64_t last_used_frame = 0;
    std::uint32_t mip_levels = 1;
    std::uint32_t first_resident_mip = 0;
    bool pinned = false;
    bool resident = true;
};

struct EvictionPlan {
    std::vector<std::uint64_t> demote_mips_handles;
    std::vector<std::uint64_t> evict_resource_handles;
    std::vector<std::uint32_t> evict_heap_indices;
};

/// Budget-aware LRU residency, mip-tail clamping, and heap-eviction planner.
class ResidencyController {
public:
    void register_resource(const ResidencyEntry& entry);
    void unregister_resource(std::uint64_t handle);
    void touch(std::uint64_t handle, std::uint64_t frame_index);
    void set_pinned(std::uint64_t handle, bool pinned);
    void mark_resident(std::uint64_t handle, bool resident);
    void mark_heap_resident(std::uint32_t heap_index, bool resident);
    void set_first_resident_mip(std::uint64_t handle, std::uint32_t mip);

    [[nodiscard]] std::optional<ResidencyEntry> get(std::uint64_t handle) const noexcept;
    [[nodiscard]] EvictionPlan plan_trim(
        std::uint64_t current_usage_bytes, std::uint64_t budget_bytes, double target_fill_ratio = 0.85) const;

    [[nodiscard]] std::size_t resident_count() const noexcept;
    [[nodiscard]] std::size_t evicted_count() const noexcept;
    [[nodiscard]] std::size_t mip_clamped_count() const noexcept;

private:
    mutable std::mutex mutex_;
    std::unordered_map<std::uint64_t, ResidencyEntry> entries_;
};

} // namespace project6::rhi

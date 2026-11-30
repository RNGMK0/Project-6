#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace project6::memory {

/// The memory contract a piece of engine-visible storage genuinely requires.
///
/// RAGE was written against Xbox unified memory, where every allocation had a CPU pointer and every
/// GPU resource was directly dereferenceable. A discrete PC GPU has no such property, so each
/// engine allocation is classified here before it reaches the host backend:
///
/// - `CpuOwned`: the engine dereferences the pointer directly and the GPU never reads it. Backed by
///   host pages (`CpuOwnedMemory`), never by a GPU resource.
/// - `GpuLocal`: GPU-only storage in a `D3D12_HEAP_TYPE_DEFAULT` heap; no CPU pointer exists.
/// - `Upload`: transient CPU-to-GPU bytes. `Device::upload`/`enqueue_upload` stage them through the
///   single bounded UPLOAD ring on the COPY queue.
/// - `Readback`: GPU-to-CPU bytes, only after an explicit fence wait.
/// - `PersistentMapped`: a bounded GPU-visible buffer the engine keeps writing across frames.
///   `Device::create_mapped_upload_buffer` gives a persistent CPU pointer plus dirty tracking.
///
/// There is deliberately no contract for a permanent CPU mirror of GPU-local memory: nothing
/// verified in the title requires it, and it would double VRAM use.
enum class MemoryContract : std::uint8_t {
    CpuOwned = 0,
    GpuLocal,
    Upload,
    Readback,
    PersistentMapped,
};

/// Host memory for structures the engine dereferences directly (CRT pools, engine metadata, devkit
/// tools working sets). Backed by a single VirtualAlloc reservation so the bytes are committed,
/// zero-filled on first touch, alignment-controllable, and owned outright.
///
/// This is not a GPU allocation: no D3D12 resource is created and no GPU virtual address is
/// fabricated for it. Addresses handed to the guest always point at real committed host pages.
class CpuOwnedMemory {
public:
    static constexpr std::size_t page_bytes = 4096U;
    static constexpr std::size_t default_alignment = 65536U;

    CpuOwnedMemory() noexcept = default;
    /// Reserves and commits `bytes` (rounded up to whole pages).
    /// `alignment` must be a power of two and at least one page.
    /// `guard_page` places a `PAGE_GUARD`/`PAGE_NOACCESS` page immediately after the allocation so an
    /// overrun faults instead of corrupting the next allocation.
    explicit CpuOwnedMemory(std::size_t bytes, std::size_t alignment = default_alignment,
                            bool guard_page = false);
    ~CpuOwnedMemory();

    CpuOwnedMemory(const CpuOwnedMemory&) = delete;
    CpuOwnedMemory& operator=(const CpuOwnedMemory&) = delete;
    CpuOwnedMemory(CpuOwnedMemory&& other) noexcept;
    CpuOwnedMemory& operator=(CpuOwnedMemory&& other) noexcept;

    [[nodiscard]] bool empty() const noexcept { return base_ == nullptr; }
    [[nodiscard]] std::size_t size() const noexcept { return size_; }
    [[nodiscard]] std::size_t alignment() const noexcept { return alignment_; }
    [[nodiscard]] bool guarded() const noexcept { return guarded_; }
    /// The directly dereferenceable base address, or null when empty.
    [[nodiscard]] std::byte* data() const noexcept { return base_; }
    [[nodiscard]] std::span<std::byte> span() const noexcept {
        return {base_, base_ ? size_ : 0U};
    }

    /// Releases the whole reservation. Called by the destructor; safe on an empty object.
    void reset() noexcept;

private:
    void* reservation_ = nullptr;
    std::size_t reservation_bytes_ = 0;
    std::byte* base_ = nullptr;
    std::size_t size_ = 0;
    std::size_t alignment_ = default_alignment;
    bool guarded_ = false;
};

/// Tracks the byte ranges a CPU wrote into persistently mapped GPU-visible memory.
///
/// Ranges stay sorted, disjoint and coalesced, so a per-field write pattern collapses into one
/// contiguous flush instead of re-uploading a whole buffer. Only used where the engine contract
/// requires persistent CPU visibility; transient uploads already know their exact size.
class DirtyRegionTracker {
public:
    struct Range {
        std::size_t begin = 0;
        std::size_t end = 0;

        [[nodiscard]] std::size_t bytes() const noexcept { return end - begin; }
        bool operator==(const Range&) const = default;
    };

    /// Marks `[offset, offset + bytes)` dirty. `limit` is the buffer size; a range that exceeds it
    /// is rejected instead of silently wrapping.
    void mark(std::size_t offset, std::size_t bytes, std::size_t limit);
    void mark_all(std::size_t limit);
    void clear() noexcept;

    [[nodiscard]] bool empty() const noexcept { return ranges_.empty(); }
    [[nodiscard]] const std::vector<Range>& ranges() const noexcept { return ranges_; }
    [[nodiscard]] std::size_t dirty_bytes() const noexcept;
    [[nodiscard]] std::size_t lowest_offset() const noexcept;
    [[nodiscard]] std::size_t highest_offset() const noexcept;
    /// Number of completed flushes, so a caller can tell whether new writes arrived since its last
    /// upload without comparing buffers.
    [[nodiscard]] std::uint64_t clear_count() const noexcept { return clear_count_; }

private:
    std::vector<Range> ranges_;
    std::uint64_t clear_count_ = 0;
};

} // namespace project6::memory

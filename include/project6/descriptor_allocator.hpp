#pragma once

#include <cstdint>
#include <optional>
#include <vector>

namespace project6::rhi {

/// A lease on [index, index + count) descriptors in a managed descriptor range.
///
/// The generation makes the lease a versioned handle: after the range is released and handed out
/// again, the old lease no longer validates, so a stale descriptor write is detected instead of
/// silently corrupting a live binding.
struct DescriptorLease {
    std::uint32_t index = 0;
    std::uint32_t count = 0;
    std::uint32_t generation = 0;

    [[nodiscard]] bool valid() const noexcept { return count != 0U; }
};

/// First-fit allocator over a fixed descriptor range, with deterministic reuse and fence-gated
/// recycle.
///
/// - ranges are kept sorted by index, so allocation always takes the lowest free index that fits;
/// - a released range is not reusable until `retire(completed_fence)` sees a completed fence at or
///   past the fence it was released with, so a descriptor a pending draw still reads is never
///   overwritten;
/// - adjacent free ranges coalesce, and each released slot bumps its generation.
class DescriptorAllocator {
public:
    explicit DescriptorAllocator(std::uint32_t capacity);

    /// Retires completed releases, then reserves `count` contiguous descriptors. Returns nullopt
    /// when no range is free yet (not an error: the caller can retire more or drain).
    [[nodiscard]] std::optional<DescriptorLease> try_allocate(std::uint32_t count,
                                                              std::uint64_t ready_fence);

    /// Returns a live lease to the deferred list. Throws std::logic_error for a stale or double
    /// release.
    void release(DescriptorLease lease, std::uint64_t retire_fence);

    /// Moves every deferred release whose fence is at or past `completed_fence` into the free set.
    /// Returns how many ranges became reusable.
    std::uint32_t retire(std::uint64_t completed_fence);

    [[nodiscard]] bool is_live(DescriptorLease lease) const noexcept;

    [[nodiscard]] std::uint32_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] std::uint32_t live_count() const noexcept { return live_count_; }
    [[nodiscard]] std::uint32_t free_count() const noexcept;
    [[nodiscard]] std::uint32_t peak_live_count() const noexcept { return peak_live_; }
    [[nodiscard]] std::uint64_t allocation_count() const noexcept { return allocations_; }
    [[nodiscard]] std::uint64_t reuse_count() const noexcept { return reuses_; }
    [[nodiscard]] std::uint64_t release_count() const noexcept { return releases_; }

private:
    struct Range {
        std::uint32_t index = 0;
        std::uint32_t count = 0;
    };
    struct Deferred {
        DescriptorLease lease{};
        std::uint64_t fence = 0;
    };

    void insert_free(std::uint32_t index, std::uint32_t count);

    std::uint32_t capacity_;
    std::vector<Range> free_;
    std::vector<Deferred> deferred_;
    std::vector<std::uint8_t> live_;
    std::vector<std::uint32_t> generation_;
    // Exact extent of the allocation covering each slot, so a lease with the right generation but a
    // shifted start or a shorter/longer count is rejected instead of freeing part of a live range.
    std::vector<std::uint32_t> allocation_start_;
    std::vector<std::uint32_t> allocation_count_;
    std::uint32_t live_count_ = 0;
    std::uint32_t peak_live_ = 0;
    std::uint64_t allocations_ = 0;
    std::uint64_t reuses_ = 0;
    std::uint64_t releases_ = 0;
};

} // namespace project6::rhi

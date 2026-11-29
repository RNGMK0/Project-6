#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>

namespace project6::rhi {

struct ConstantAllocation {
    std::size_t offset;
    std::size_t size;

    bool operator==(const ConstantAllocation&) const = default;
};

// Allocates contiguous ranges in a caller-owned upload buffer. The caller
// serializes access and supplies completions from a single GPU queue.
class ConstantRing {
public:
    static constexpr std::size_t alignment = 256;

    explicit ConstantRing(std::size_t capacity);
    ConstantRing(const ConstantRing&) = delete;
    ConstantRing& operator=(const ConstantRing&) = delete;

    // Offsets and sizes are aligned. A request that exceeds available capacity
    // returns nullopt. Finish each reservation before the next.
    [[nodiscard]] std::optional<ConstantAllocation> reserve(std::size_t bytes, std::uint64_t fence);

    // Commit before the GPU can read the range. Cancel if recording is abandoned.
    void commit() noexcept;
    void cancel() noexcept;

    // Completions increase monotonically and cannot reach an uncommitted fence.
    void retire(std::uint64_t completed_fence);
    [[nodiscard]] std::optional<std::uint64_t> oldest_fence() const noexcept;

private:
    struct Entry {
        ConstantAllocation range;
        std::uint64_t fence;
    };

    std::size_t capacity_;
    std::deque<Entry> entries_;
    std::uint64_t completed_fence_ = 0;
    bool pending_ = false;
};

} // namespace project6::rhi

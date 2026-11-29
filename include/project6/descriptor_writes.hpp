#pragma once

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <span>
#include <vector>

namespace project6::rhi {

struct DescriptorRange {
    std::uint32_t first;
    std::uint32_t count;

    bool operator==(const DescriptorRange&) const = default;
};

class DescriptorWrites {
public:
    explicit DescriptorWrites(std::uint32_t capacity);

    // Call after updating the descriptor records. Multiple writers can notify concurrently.
    void notify(DescriptorRange range);

    // Returns sorted, coalesced slot ranges and clears the observed notifications.
    [[nodiscard]] std::vector<DescriptorRange> take();

private:
    std::uint32_t capacity_;
    std::vector<std::uint64_t> words_;
    std::vector<std::size_t> dirty_words_;
    std::mutex mutex_;
};

// Compare stable snapshots in validation mode. Reported ranges come from take().
[[nodiscard]] std::vector<DescriptorRange> find_unreported_descriptor_writes(
    std::span<const std::byte> before, std::span<const std::byte> after,
    std::size_t bytes_per_slot, std::span<const DescriptorRange> reported);

} // namespace project6::rhi

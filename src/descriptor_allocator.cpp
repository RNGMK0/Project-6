#include "project6/descriptor_allocator.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace project6::rhi {

DescriptorAllocator::DescriptorAllocator(std::uint32_t capacity) : capacity_(capacity) {
    if (capacity == 0U || capacity > 0x40000000U) {
        throw std::invalid_argument("DescriptorAllocator capacity must be in (0, 2^30]");
    }
    free_.push_back(Range{0U, capacity});
    live_.assign(capacity, 0U);
    generation_.assign(capacity, 0U);
    allocation_start_.assign(capacity, 0U);
    allocation_count_.assign(capacity, 0U);
}

std::optional<DescriptorLease> DescriptorAllocator::try_allocate(std::uint32_t count,
                                                                std::uint64_t ready_fence) {
    if (count == 0U || count > capacity_) {
        return std::nullopt;
    }
    (void)retire(ready_fence);
    for (std::size_t r = 0; r < free_.size(); ++r) {
        if (free_[r].count < count) {
            continue;
        }
        const auto index = free_[r].index;
        const auto generation = generation_[index];
        for (std::uint32_t i = 0; i < count; ++i) {
            live_[index + i] = 1U;
            allocation_start_[index + i] = index;
            allocation_count_[index + i] = count;
        }
        if (generation > 0U) {
            ++reuses_;
        }
        ++allocations_;
        if (free_[r].count == count) {
            free_.erase(free_.begin() + static_cast<std::ptrdiff_t>(r));
        } else {
            free_[r].index += count;
            free_[r].count -= count;
        }
        live_count_ += count;
        peak_live_ = std::max(peak_live_, live_count_);
        return DescriptorLease{index, count, generation};
    }
    return std::nullopt;
}

void DescriptorAllocator::release(DescriptorLease lease, std::uint64_t retire_fence) {
    if (!lease.valid() || lease.index > capacity_ || lease.count > capacity_ - lease.index) {
        throw std::logic_error("Descriptor lease is outside the managed range");
    }
    if (!is_live(lease)) {
        throw std::logic_error("Descriptor lease is stale: released twice or written after release");
    }
    for (std::uint32_t i = 0; i < lease.count; ++i) {
        live_[lease.index + i] = 0U;
        ++generation_[lease.index + i];
    }
    live_count_ -= lease.count;
    ++releases_;
    deferred_.push_back(Deferred{lease, retire_fence});
    std::sort(deferred_.begin(), deferred_.end(),
              [](const Deferred& a, const Deferred& b) { return a.fence < b.fence; });
}

std::uint32_t DescriptorAllocator::retire(std::uint64_t completed_fence) {
    std::uint32_t retired = 0U;
    std::size_t consumed = 0U;
    while (consumed < deferred_.size() && deferred_[consumed].fence <= completed_fence) {
        insert_free(deferred_[consumed].lease.index, deferred_[consumed].lease.count);
        ++consumed;
        ++retired;
    }
    if (consumed != 0U) {
        deferred_.erase(deferred_.begin(), deferred_.begin() + static_cast<std::ptrdiff_t>(consumed));
    }
    return retired;
}

bool DescriptorAllocator::is_live(DescriptorLease lease) const noexcept {
    if (!lease.valid() || lease.index >= capacity_ || lease.count > capacity_ - lease.index) {
        return false;
    }
    if (generation_[lease.index] != lease.generation) {
        return false;
    }
    for (std::uint32_t i = 0; i < lease.count; ++i) {
        if (live_[lease.index + i] == 0U || allocation_start_[lease.index + i] != lease.index ||
            allocation_count_[lease.index + i] != lease.count) {
            return false;
        }
    }
    return true;
}

std::uint32_t DescriptorAllocator::free_count() const noexcept {
    std::uint32_t total = 0U;
    for (const auto& range : free_) {
        total += range.count;
    }
    return total;
}

void DescriptorAllocator::insert_free(std::uint32_t index, std::uint32_t count) {
    const auto offset = static_cast<std::size_t>(std::distance(
        free_.begin(), std::lower_bound(free_.begin(), free_.end(), index,
                                        [](const Range& range, std::uint32_t value) {
                                            return range.index < value;
                                        })));
    free_.insert(free_.begin() + static_cast<std::ptrdiff_t>(offset), Range{index, count});
    // Coalesce with the following range first, then with the preceding one, so a run released in
    // any order becomes one range. Order is preserved for deterministic first-fit. Indexing (not
    // the pre-insert iterator) is used because vector::insert invalidates iterators.
    if (offset + 1 < free_.size() &&
        free_[offset].index + free_[offset].count == free_[offset + 1].index) {
        free_[offset].count += free_[offset + 1].count;
        free_.erase(free_.begin() + static_cast<std::ptrdiff_t>(offset + 1));
    }
    if (offset != 0U && free_[offset - 1].index + free_[offset - 1].count == free_[offset].index) {
        free_[offset - 1].count += free_[offset].count;
        free_.erase(free_.begin() + static_cast<std::ptrdiff_t>(offset));
    }
}

} // namespace project6::rhi

#include "project6/constant_ring.hpp"

#include <stdexcept>

namespace project6::rhi {

ConstantRing::ConstantRing(std::size_t capacity) : capacity_(capacity) {
    if (!capacity || capacity % alignment != 0) {
        throw std::invalid_argument("Constant ring capacity must be a positive multiple of 256 bytes");
    }
}

std::optional<ConstantAllocation> ConstantRing::reserve(std::size_t bytes, std::uint64_t fence) {
    if (pending_) {
        throw std::logic_error("Finish the pending constant reservation first");
    }
    if (!bytes || fence <= completed_fence_ || (!entries_.empty() && fence < entries_.back().fence)) {
        throw std::invalid_argument("Constant reservation needs a positive size and an ordered future fence");
    }
    if (bytes > capacity_) {
        return std::nullopt;
    }

    // Capacity is aligned, so rounding a size within capacity cannot overflow.
    const auto size = (bytes + (alignment - 1)) & ~(alignment - 1);
    std::size_t offset = 0;
    if (!entries_.empty()) {
        const auto& newest = entries_.back().range;
        const auto oldest_offset = entries_.front().range.offset;
        offset = newest.offset + newest.size;
        if (offset == capacity_) {
            offset = 0;
        }
        if (offset == oldest_offset) {
            return std::nullopt;
        }
        if (offset < oldest_offset) {
            if (size > oldest_offset - offset) {
                return std::nullopt;
            }
        } else if (size > capacity_ - offset) {
            if (size > oldest_offset) {
                return std::nullopt;
            }
            offset = 0;
        }
    }

    const ConstantAllocation range{offset, size};
    entries_.push_back({range, fence});
    pending_ = true;
    return range;
}

void ConstantRing::commit() noexcept {
    pending_ = false;
}

void ConstantRing::cancel() noexcept {
    if (pending_) {
        entries_.pop_back();
        pending_ = false;
    }
}

void ConstantRing::retire(std::uint64_t completed_fence) {
    if (completed_fence < completed_fence_ || (pending_ && completed_fence >= entries_.back().fence)) {
        throw std::invalid_argument("Constant ring completion is out of order or reaches an uncommitted reservation");
    }
    while (!entries_.empty() && entries_.front().fence <= completed_fence) {
        entries_.pop_front();
    }
    completed_fence_ = completed_fence;
}

std::optional<std::uint64_t> ConstantRing::oldest_fence() const noexcept {
    if (entries_.empty() || (pending_ && entries_.size() == 1)) {
        return std::nullopt;
    }
    return entries_.front().fence;
}

} // namespace project6::rhi

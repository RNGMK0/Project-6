#include "project6/memory_contracts.hpp"

#include <windows.h>

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace project6::memory {

namespace {

constexpr std::size_t round_up(std::size_t value, std::size_t alignment) noexcept {
    return (value + alignment - 1U) & ~(alignment - 1U);
}

bool is_power_of_two(std::size_t value) noexcept {
    return value != 0U && (value & (value - 1U)) == 0U;
}

std::size_t commit_page_size() {
    SYSTEM_INFO info{};
    GetSystemInfo(&info);
    return info.dwPageSize ? static_cast<std::size_t>(info.dwPageSize) : CpuOwnedMemory::page_bytes;
}

} // namespace

CpuOwnedMemory::CpuOwnedMemory(std::size_t bytes, std::size_t alignment, bool guard_page) {
    if (bytes == 0U) {
        throw std::invalid_argument("CpuOwnedMemory requires a nonzero byte size");
    }
    if (!is_power_of_two(alignment) || alignment < page_bytes) {
        throw std::invalid_argument("CpuOwnedMemory alignment must be a power of two of at least one page");
    }
    const std::size_t page = commit_page_size();
    if (alignment < page || (alignment % page) != 0U) {
        throw std::invalid_argument("CpuOwnedMemory alignment must be a whole number of system pages");
    }
    if (bytes > std::numeric_limits<std::size_t>::max() - (page - 1U)) {
        throw std::overflow_error("CpuOwnedMemory size overflows the page count");
    }

    const std::size_t committed = round_up(bytes, page);
    std::size_t wanted = committed;
    if (guard_page) {
        if (wanted > std::numeric_limits<std::size_t>::max() - page) {
            throw std::overflow_error("CpuOwnedMemory guard page overflows the allocation size");
        }
        wanted += page;
    }
    if (wanted > std::numeric_limits<std::size_t>::max() - alignment) {
        throw std::overflow_error("CpuOwnedMemory reservation overflows the address range");
    }

    // One reservation owns the address range; the committed window starts on the requested
    // alignment inside it. VirtualAlloc already returns 64 KiB-aligned memory, so larger alignments
    // only skip a few pages.
    const std::size_t reserve_bytes = wanted + alignment;
    void* reservation = VirtualAlloc(nullptr, reserve_bytes, MEM_RESERVE, PAGE_NOACCESS);
    if (!reservation) {
        throw std::runtime_error("VirtualAlloc(MEM_RESERVE) failed for CpuOwnedMemory");
    }

    const auto raw = reinterpret_cast<std::uintptr_t>(reservation);
    const auto aligned_address = round_up(raw + page, alignment);
    void* committed_base = VirtualAlloc(reinterpret_cast<void*>(aligned_address), wanted, MEM_COMMIT,
                                        PAGE_READWRITE);
    if (!committed_base) {
        VirtualFree(reservation, 0, MEM_RELEASE);
        throw std::runtime_error("VirtualAlloc(MEM_COMMIT) failed for CpuOwnedMemory");
    }

    if (guard_page) {
        DWORD previous = 0;
        void* guard_address = static_cast<std::byte*>(committed_base) + committed;
        if (!VirtualProtect(guard_address, page, PAGE_READWRITE | PAGE_GUARD, &previous)) {
            VirtualFree(reservation, 0, MEM_RELEASE);
            throw std::runtime_error("VirtualProtect(PAGE_GUARD) failed for CpuOwnedMemory");
        }
    }

    reservation_ = reservation;
    reservation_bytes_ = reserve_bytes;
    base_ = static_cast<std::byte*>(committed_base);
    size_ = bytes;
    alignment_ = alignment;
    guarded_ = guard_page;
}

CpuOwnedMemory::~CpuOwnedMemory() { reset(); }

CpuOwnedMemory::CpuOwnedMemory(CpuOwnedMemory&& other) noexcept
    : reservation_(other.reservation_),
      reservation_bytes_(other.reservation_bytes_),
      base_(other.base_),
      size_(other.size_),
      alignment_(other.alignment_),
      guarded_(other.guarded_) {
    other.reservation_ = nullptr;
    other.reservation_bytes_ = 0U;
    other.base_ = nullptr;
    other.size_ = 0U;
}

CpuOwnedMemory& CpuOwnedMemory::operator=(CpuOwnedMemory&& other) noexcept {
    if (this != &other) {
        reset();
        reservation_ = other.reservation_;
        reservation_bytes_ = other.reservation_bytes_;
        base_ = other.base_;
        size_ = other.size_;
        alignment_ = other.alignment_;
        guarded_ = other.guarded_;
        other.reservation_ = nullptr;
        other.reservation_bytes_ = 0U;
        other.base_ = nullptr;
        other.size_ = 0U;
    }
    return *this;
}

void CpuOwnedMemory::reset() noexcept {
    if (reservation_) {
        // MEM_RELEASE ignores the size argument and frees the whole reservation, including the
        // committed window and its guard page.
        (void)VirtualFree(reservation_, 0U, MEM_RELEASE);
    }
    reservation_ = nullptr;
    reservation_bytes_ = 0U;
    base_ = nullptr;
    size_ = 0U;
    guarded_ = false;
}

void DirtyRegionTracker::mark(std::size_t offset, std::size_t bytes, std::size_t limit) {
    if (bytes == 0U) {
        return;
    }
    if (offset > limit || bytes > limit - offset) {
        throw std::out_of_range("DirtyRegionTracker range lies outside the buffer");
    }
    const Range incoming{offset, offset + bytes};

    // Insert into the address-ordered, disjoint range list and absorb every overlapping or
    // adjacent neighbour, so repeated field writes stay coalesced.
    auto pos = std::lower_bound(ranges_.begin(), ranges_.end(), incoming,
                                [](const Range& a, const Range& b) { return a.begin < b.begin; });
    auto merged = incoming;
    auto it = pos;
    while (it != ranges_.end() && it->begin <= merged.end) {
        merged.end = std::max(merged.end, it->end);
        it = ranges_.erase(it);
    }
    while (pos != ranges_.begin()) {
        const auto previous = pos - 1;
        if (previous->end < merged.begin) {
            break;
        }
        merged.begin = std::min(merged.begin, previous->begin);
        merged.end = std::max(merged.end, previous->end);
        pos = ranges_.erase(previous);
    }
    ranges_.insert(pos, merged);
}

void DirtyRegionTracker::mark_all(std::size_t limit) {
    if (limit != 0U) {
        mark(0U, limit, limit);
    }
}

void DirtyRegionTracker::clear() noexcept {
    if (!ranges_.empty()) {
        ranges_.clear();
        ++clear_count_;
    }
}

std::size_t DirtyRegionTracker::dirty_bytes() const noexcept {
    std::size_t total = 0U;
    for (const auto& range : ranges_) {
        total += range.bytes();
    }
    return total;
}

std::size_t DirtyRegionTracker::lowest_offset() const noexcept {
    return ranges_.empty() ? 0U : ranges_.front().begin;
}

std::size_t DirtyRegionTracker::highest_offset() const noexcept {
    return ranges_.empty() ? 0U : ranges_.back().end;
}

} // namespace project6::memory

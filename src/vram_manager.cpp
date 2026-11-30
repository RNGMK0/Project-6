#include "project6/vram_manager.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace project6::rhi {

namespace {

constexpr std::size_t align_up_size(std::size_t value, std::size_t alignment) noexcept {
    const std::size_t mask = alignment - 1U;
    return (value + mask) & ~mask;
}

constexpr std::uint64_t align_up_u64(std::uint64_t value, std::uint64_t alignment) noexcept {
    const std::uint64_t mask = alignment - 1ULL;
    return (value + mask) & ~mask;
}

bool is_power_of_two(std::uint64_t v) noexcept {
    return v != 0ULL && (v & (v - 1ULL)) == 0ULL;
}

} // namespace

BoundedStagingRing::BoundedStagingRing(std::size_t capacity_bytes) : capacity_(capacity_bytes) {
    if (capacity_bytes < 512U) {
        throw std::invalid_argument("Staging ring capacity must be at least 512 bytes");
    }
}

void BoundedStagingRing::retire_locked(std::uint64_t completed_fence) {
    while (!live_.empty() && live_.front().fence_value <= completed_fence) {
        used_bytes_ -= live_.front().size;
        live_.pop_front();
    }
    if (live_.empty()) {
        head_ = 0;
        tail_ = 0;
        used_bytes_ = 0;
    } else {
        tail_ = live_.front().offset;
    }
}

std::optional<StagingAllocation> BoundedStagingRing::try_reserve(
    std::size_t size_bytes, std::size_t alignment, std::uint64_t fence_value, std::uint64_t completed_fence) {
    if (size_bytes == 0U || !is_power_of_two(alignment)) {
        throw std::invalid_argument("Staging reservation requires nonzero size and power-of-two alignment");
    }
    std::lock_guard lock(mutex_);
    retire_locked(completed_fence);
    if (size_bytes > capacity_) {
        return std::nullopt;
    }

    std::optional<std::size_t> placed_offset;
    std::size_t next_head = head_;

    if (live_.empty()) {
        placed_offset = 0;
        next_head = size_bytes;
    } else if (head_ > tail_) {
        const std::size_t aligned_head = align_up_size(head_, alignment);
        if (aligned_head <= capacity_ && size_bytes <= capacity_ - aligned_head) {
            placed_offset = aligned_head;
            next_head = aligned_head + size_bytes;
        } else if (size_bytes <= tail_) {
            // Wrap contiguously to offset 0 behind the oldest live tail.
            placed_offset = 0;
            next_head = size_bytes;
        }
    } else {
        // head_ <= tail_ and ring is non-empty: only middle region [aligned_head, tail_) is free.
        const std::size_t aligned_head = align_up_size(head_, alignment);
        if (aligned_head <= tail_ && size_bytes <= tail_ - aligned_head) {
            placed_offset = aligned_head;
            next_head = aligned_head + size_bytes;
        }
    }

    if (!placed_offset.has_value()) {
        return std::nullopt;
    }

    StagingAllocation alloc{*placed_offset, size_bytes, fence_value};
    live_.push_back(alloc);
    if (live_.size() == 1U) {
        tail_ = alloc.offset;
    }
    head_ = next_head;
    used_bytes_ += size_bytes;
    ++allocations_;
    return alloc;
}

void BoundedStagingRing::update_last_fence(std::uint64_t old_fence, std::uint64_t new_fence) {
    std::lock_guard lock(mutex_);
    for (auto it = live_.rbegin(); it != live_.rend(); ++it) {
        if (it->fence_value == old_fence) {
            it->fence_value = new_fence;
            return;
        }
    }
}

void BoundedStagingRing::cancel_last(std::uint64_t fence_value) {
    const std::lock_guard lock(mutex_);
    if (live_.empty() || live_.back().fence_value != fence_value) {
        return;
    }
    used_bytes_ -= live_.back().size;
    live_.pop_back();
    --allocations_;
    head_ = live_.empty() ? 0 : live_.back().offset + live_.back().size;
    tail_ = live_.empty() ? 0 : live_.front().offset;
}

std::size_t BoundedStagingRing::retire(std::uint64_t completed_fence) {
    std::lock_guard lock(mutex_);
    const std::size_t before = live_.size();
    retire_locked(completed_fence);
    return before - live_.size();
}

std::optional<std::uint64_t> BoundedStagingRing::oldest_fence() const noexcept {
    std::lock_guard lock(mutex_);
    if (live_.empty()) {
        return std::nullopt;
    }
    return live_.front().fence_value;
}

std::size_t BoundedStagingRing::used_bytes() const noexcept {
    std::lock_guard lock(mutex_);
    return used_bytes_;
}

std::uint64_t BoundedStagingRing::reused_allocations() const noexcept {
    std::lock_guard lock(mutex_);
    return allocations_;
}

HeapSuballocator::HeapSuballocator(std::uint64_t default_chunk_bytes)
    : default_chunk_bytes_(default_chunk_bytes) {
    constexpr std::uint64_t placement = 65536ULL;
    if (default_chunk_bytes_ < placement) {
        throw std::invalid_argument("Heap chunk size must be at least 64 KiB");
    }
    if (default_chunk_bytes_ > (std::numeric_limits<std::uint64_t>::max)() / 8ULL) {
        throw std::invalid_argument("Heap chunk size is too large for a size-class ladder");
    }
    const auto round_up_placement = [](std::uint64_t value) noexcept -> std::uint64_t {
        return (value + placement - 1ULL) & ~(placement - 1ULL);
    };
    // Ladder around the configured chunk size: 1/16, 1/4, 1x and 4x, each rounded to the placement
    // alignment and strictly increasing, so a small resource no longer drags a full default chunk.
    classes_[0] = std::max(placement, round_up_placement(default_chunk_bytes_ / 16ULL));
    classes_[1] = std::max(round_up_placement(default_chunk_bytes_ / 4ULL), classes_[0] + placement);
    classes_[2] = std::max(round_up_placement(default_chunk_bytes_), classes_[1] + placement);
    classes_[3] = std::max(round_up_placement(default_chunk_bytes_ * 4ULL), classes_[2] + placement);
}

std::uint64_t HeapSuballocator::suggest_chunk_bytes(
    std::uint64_t request, std::uint64_t alignment) const noexcept {
    constexpr std::uint64_t placement = 65536ULL;
    std::uint64_t required = std::max(request, std::max(alignment, placement));
    if (required > (std::numeric_limits<std::uint64_t>::max)() - (placement - 1ULL)) {
        return 0ULL;
    }
    required = (required + placement - 1ULL) & ~(placement - 1ULL);
    for (const auto candidate : classes_) {
        if (candidate >= required) {
            return candidate;
        }
    }
    return required;
}

std::uint64_t HeapSuballocator::size_class_bytes(std::uint32_t heap_index) const noexcept {
    std::lock_guard lock(mutex_);
    return heap_index < chunks_.size() ? chunks_[heap_index].class_bytes : 0ULL;
}

std::uint32_t HeapSuballocator::add_chunk(HeapKind kind, std::uint64_t bytes) {
    if (bytes == 0ULL) {
        throw std::invalid_argument("Heap chunk must have nonzero byte size");
    }
    std::lock_guard lock(mutex_);
    if (chunks_.size() >= static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max())) {
        throw std::length_error("HeapSuballocator exhausted the 32-bit heap chunk index space");
    }
    const auto idx = static_cast<std::uint32_t>(chunks_.size());
    Chunk c;
    c.kind = kind;
    c.capacity = bytes;
    c.free_list.push_back({0ULL, bytes});
    for (const auto candidate : classes_) {
        if (candidate == bytes) {
            c.class_bytes = candidate;
            break;
        }
    }
    chunks_.push_back(std::move(c));
    return idx;
}

std::optional<SuballocationBlock> HeapSuballocator::try_allocate(
    HeapKind kind, std::uint64_t size, std::uint64_t alignment) {
    if (size == 0ULL || !is_power_of_two(alignment)) {
        throw std::invalid_argument("Heap suballocation requires nonzero size and power-of-two alignment");
    }
    std::lock_guard lock(mutex_);

    // Address-ordered best fit: least leftover inside the chosen range, lowest offer otherwise.
    bool found = false;
    std::uint32_t best_chunk = 0;
    std::size_t best_range = 0;
    std::uint64_t best_waste = 0;
    for (std::uint32_t i = 0; i < chunks_.size(); ++i) {
        const auto& chunk = chunks_[i];
        if (chunk.kind != kind || !chunk.resident) {
            continue;
        }
        for (std::size_t r = 0; r < chunk.free_list.size(); ++r) {
            const auto range = chunk.free_list[r];
            const std::uint64_t aligned = align_up_u64(range.offset, alignment);
            if (aligned < range.offset) {
                continue;
            }
            const std::uint64_t pad = aligned - range.offset;
            if (range.size < pad || range.size - pad < size) {
                continue;
            }
            const std::uint64_t waste = range.size - pad - size;
            if (!found || waste < best_waste) {
                found = true;
                best_chunk = i;
                best_range = r;
                best_waste = waste;
            }
        }
    }
    if (!found) {
        return std::nullopt;
    }

    auto& chunk = chunks_[best_chunk];
    const auto range = chunk.free_list[best_range];
    const std::uint64_t aligned = align_up_u64(range.offset, alignment);
    const std::uint64_t pad = aligned - range.offset;
    const std::uint64_t end = range.offset + range.size;
    const std::uint64_t alloc_end = aligned + size;
    chunk.free_list.erase(chunk.free_list.begin() + static_cast<std::ptrdiff_t>(best_range));
    if (pad > 0ULL) {
        chunk.free_list.insert(chunk.free_list.begin() + static_cast<std::ptrdiff_t>(best_range),
                               FreeRange{range.offset, pad});
        ++best_range;
    }
    if (alloc_end < end) {
        chunk.free_list.insert(chunk.free_list.begin() + static_cast<std::ptrdiff_t>(best_range),
                               FreeRange{alloc_end, end - alloc_end});
    }
    chunk.allocated_bytes += size;
    ++chunk.live_allocations;
    return SuballocationBlock{best_chunk, aligned, size};
}

HeapFreeResult HeapSuballocator::free(const SuballocationBlock& block) {
    if (!block.is_valid()) {
        return {};
    }
    std::lock_guard lock(mutex_);
    if (block.heap_index >= chunks_.size()) {
        throw std::out_of_range("HeapSuballocator::free invalid heap chunk index");
    }
    auto& chunk = chunks_[block.heap_index];
    if (block.offset > chunk.capacity || block.size > chunk.capacity - block.offset) {
        throw std::logic_error("HeapSuballocator::free range lies outside its heap chunk");
    }
    if (chunk.live_allocations == 0U || chunk.allocated_bytes < block.size) {
        throw std::logic_error("HeapSuballocator::free has no matching live allocation");
    }
    const FreeRange returning{block.offset, block.size};
    auto pos = std::lower_bound(chunk.free_list.begin(), chunk.free_list.end(), returning,
                                [](const FreeRange& a, const FreeRange& b) { return a.offset < b.offset; });
    if (pos != chunk.free_list.end() && block.offset + block.size > pos->offset) {
        throw std::logic_error("HeapSuballocator::free overlaps a free block (double free)");
    }
    if (pos != chunk.free_list.begin()) {
        const auto prev = pos - 1;
        if (prev->offset + prev->size > block.offset) {
            throw std::logic_error("HeapSuballocator::free overlaps a free block (double free)");
        }
    }
    chunk.allocated_bytes -= block.size;
    --chunk.live_allocations;
    auto inserted = chunk.free_list.insert(pos, returning);
    if (inserted + 1 != chunk.free_list.end() && inserted->offset + inserted->size == (inserted + 1)->offset) {
        inserted->size += (inserted + 1)->size;
        chunk.free_list.erase(inserted + 1);
    }
    if (inserted != chunk.free_list.begin()) {
        auto prev = inserted - 1;
        if (prev->offset + prev->size == inserted->offset) {
            prev->size += inserted->size;
            chunk.free_list.erase(inserted);
        }
    }
    // A chunk that just became empty loses any previous quiescence proof: the backend must attach a
    // fresh one that covers all work submitted up to this point before the chunk may be reclaimed.
    const bool became_empty = chunk.live_allocations == 0U;
    if (became_empty) {
        chunk.quiescence_direct = 0ULL;
        chunk.quiescence_copy = 0ULL;
        chunk.quiescence_known = false;
    }
    return HeapFreeResult{became_empty, block.heap_index};
}

void HeapSuballocator::set_chunk_resident(std::uint32_t heap_index, bool resident) {
    std::lock_guard lock(mutex_);
    if (heap_index < chunks_.size()) {
        chunks_[heap_index].resident = resident;
    }
}

std::uint64_t HeapSuballocator::chunk_used_bytes(std::uint32_t heap_index) const noexcept {
    std::lock_guard lock(mutex_);
    return heap_index < chunks_.size() ? chunks_[heap_index].allocated_bytes : 0ULL;
}

bool HeapSuballocator::chunk_resident(std::uint32_t heap_index) const noexcept {
    std::lock_guard lock(mutex_);
    return heap_index < chunks_.size() && !chunks_[heap_index].retired && chunks_[heap_index].resident;
}

std::size_t HeapSuballocator::chunk_count() const noexcept {
    std::lock_guard lock(mutex_);
    std::size_t total = 0U;
    for (const auto& c : chunks_) {
        if (!c.retired) {
            ++total;
        }
    }
    return total;
}

std::size_t HeapSuballocator::live_allocation_count() const noexcept {
    std::lock_guard lock(mutex_);
    std::size_t total = 0U;
    for (const auto& c : chunks_) {
        total += c.live_allocations;
    }
    return total;
}

std::uint64_t HeapSuballocator::total_allocated_bytes() const noexcept {
    std::lock_guard lock(mutex_);
    std::uint64_t total = 0ULL;
    for (const auto& c : chunks_) {
        total += c.allocated_bytes;
    }
    return total;
}

std::uint64_t HeapSuballocator::total_chunk_bytes() const noexcept {
    std::lock_guard lock(mutex_);
    std::uint64_t total = 0ULL;
    for (const auto& c : chunks_) {
        total += c.capacity;
    }
    return total;
}

std::uint64_t HeapSuballocator::chunk_free_bytes(std::uint32_t heap_index) const noexcept {
    std::lock_guard lock(mutex_);
    if (heap_index >= chunks_.size() || chunks_[heap_index].retired) {
        return 0ULL;
    }
    std::uint64_t total = 0ULL;
    for (const auto& range : chunks_[heap_index].free_list) {
        total += range.size;
    }
    return total;
}

std::uint64_t HeapSuballocator::chunk_largest_free_bytes(std::uint32_t heap_index) const noexcept {
    std::lock_guard lock(mutex_);
    if (heap_index >= chunks_.size() || chunks_[heap_index].retired) {
        return 0ULL;
    }
    std::uint64_t largest = 0ULL;
    for (const auto& range : chunks_[heap_index].free_list) {
        largest = std::max(largest, range.size);
    }
    return largest;
}

std::uint64_t HeapSuballocator::total_free_bytes() const noexcept {
    std::lock_guard lock(mutex_);
    std::uint64_t total = 0ULL;
    for (const auto& c : chunks_) {
        for (const auto& range : c.free_list) {
            total += range.size;
        }
    }
    return total;
}

std::uint64_t HeapSuballocator::largest_free_block_bytes() const noexcept {
    std::lock_guard lock(mutex_);
    std::uint64_t largest = 0ULL;
    for (const auto& c : chunks_) {
        for (const auto& range : c.free_list) {
            largest = std::max(largest, range.size);
        }
    }
    return largest;
}

std::size_t HeapSuballocator::empty_chunk_count() const noexcept {
    std::lock_guard lock(mutex_);
    std::size_t empty = 0U;
    for (const auto& c : chunks_) {
        if (!c.retired && c.live_allocations == 0U) {
            ++empty;
        }
    }
    return empty;
}

void HeapSuballocator::set_chunk_quiescence(
    std::uint32_t heap_index, std::uint64_t direct_fence, std::uint64_t copy_fence) {
    std::lock_guard lock(mutex_);
    if (heap_index >= chunks_.size()) {
        throw std::out_of_range("HeapSuballocator::set_chunk_quiescence invalid heap chunk index");
    }
    auto& chunk = chunks_[heap_index];
    if (chunk.retired || chunk.live_allocations != 0U) {
        // The proof only ever attaches to an empty chunk; work submitted while it was still in use is
        // covered because the caller snapshots the queue sequence at the moment it empties.
        return;
    }
    chunk.quiescence_direct = std::max(chunk.quiescence_direct, direct_fence);
    chunk.quiescence_copy = std::max(chunk.quiescence_copy, copy_fence);
    chunk.quiescence_known = true;
}

std::vector<std::uint32_t> HeapSuballocator::reclaimable_chunks(
    std::uint64_t completed_direct, std::uint64_t completed_copy) const {
    std::lock_guard lock(mutex_);
    std::vector<std::uint32_t> out;
    for (std::uint32_t i = 0; i < chunks_.size(); ++i) {
        const auto& c = chunks_[i];
        if (c.retired || c.capacity == 0ULL || c.live_allocations != 0U || !c.quiescence_known) {
            continue;
        }
        if (c.quiescence_direct <= completed_direct && c.quiescence_copy <= completed_copy) {
            out.push_back(i);
        }
    }
    return out;
}

std::uint64_t HeapSuballocator::retire_chunk(std::uint32_t heap_index) {
    std::lock_guard lock(mutex_);
    if (heap_index >= chunks_.size()) {
        throw std::out_of_range("HeapSuballocator::retire_chunk invalid heap chunk index");
    }
    auto& chunk = chunks_[heap_index];
    if (chunk.retired) {
        return 0ULL;
    }
    if (chunk.live_allocations != 0U) {
        throw std::logic_error("cannot retire a heap chunk that still has live allocations");
    }
    const auto capacity = chunk.capacity;
    chunk.capacity = 0ULL;
    chunk.allocated_bytes = 0ULL;
    chunk.class_bytes = 0ULL;
    chunk.free_list.clear();
    chunk.resident = false;
    chunk.quiescence_known = false;
    chunk.retired = true;
    reclaimed_bytes_ += capacity;
    ++reclaimed_chunks_;
    return capacity;
}

std::uint64_t HeapSuballocator::total_reclaimed_bytes() const noexcept {
    std::lock_guard lock(mutex_);
    return reclaimed_bytes_;
}

std::size_t HeapSuballocator::reclaimed_chunk_count() const noexcept {
    std::lock_guard lock(mutex_);
    return reclaimed_chunks_;
}

std::size_t HeapSuballocator::pending_reclaim_chunk_count() const noexcept {
    std::lock_guard lock(mutex_);
    std::size_t pending = 0U;
    for (const auto& c : chunks_) {
        if (!c.retired && c.capacity != 0ULL && c.live_allocations == 0U) {
            ++pending;
        }
    }
    return pending;
}

std::vector<HeapSizeClassStats> HeapSuballocator::size_class_stats() const {
    std::lock_guard lock(mutex_);
    std::vector<HeapSizeClassStats> out;
    out.reserve(kSizeClassCount + 1U);
    for (const auto candidate : classes_) {
        HeapSizeClassStats entry;
        entry.class_bytes = candidate;
        out.push_back(entry);
    }
    HeapSizeClassStats dedicated;
    bool has_dedicated = false;
    for (const auto& chunk : chunks_) {
        if (chunk.retired || chunk.capacity == 0ULL) {
            continue;
        }
        std::uint64_t free_bytes = 0ULL;
        for (const auto& range : chunk.free_list) {
            free_bytes += range.size;
        }
        HeapSizeClassStats* entry = nullptr;
        if (chunk.class_bytes == 0ULL) {
            has_dedicated = true;
            entry = &dedicated;
        } else {
            for (auto& candidate : out) {
                if (candidate.class_bytes == chunk.class_bytes) {
                    entry = &candidate;
                    break;
                }
            }
        }
        if (!entry) {
            continue;
        }
        ++entry->chunk_count;
        entry->capacity_bytes += chunk.capacity;
        entry->allocated_bytes += chunk.allocated_bytes;
        entry->free_bytes += free_bytes;
    }
    if (has_dedicated) {
        out.push_back(dedicated);
    }
    return out;
}

void ResidencyController::register_resource(const ResidencyEntry& entry) {
    std::lock_guard lock(mutex_);
    entries_[entry.handle] = entry;
}

void ResidencyController::unregister_resource(std::uint64_t handle) {
    std::lock_guard lock(mutex_);
    entries_.erase(handle);
}

void ResidencyController::touch(std::uint64_t handle, std::uint64_t frame_index) {
    std::lock_guard lock(mutex_);
    if (const auto it = entries_.find(handle); it != entries_.end()) {
        it->second.last_used_frame = std::max(it->second.last_used_frame, frame_index);
    }
}

void ResidencyController::set_pinned(std::uint64_t handle, bool pinned) {
    std::lock_guard lock(mutex_);
    if (const auto it = entries_.find(handle); it != entries_.end()) {
        it->second.pinned = pinned;
    }
}

void ResidencyController::mark_resident(std::uint64_t handle, bool resident) {
    std::lock_guard lock(mutex_);
    if (const auto it = entries_.find(handle); it != entries_.end()) {
        it->second.resident = resident;
    }
}

void ResidencyController::mark_heap_resident(std::uint32_t heap_index, bool resident) {
    std::lock_guard lock(mutex_);
    for (auto& [_, e] : entries_) {
        if (e.heap_index == heap_index) {
            e.resident = resident;
        }
    }
}

void ResidencyController::set_first_resident_mip(std::uint64_t handle, std::uint32_t mip) {
    std::lock_guard lock(mutex_);
    if (const auto it = entries_.find(handle); it != entries_.end()) {
        // A single-subresource resource has no mip tail to drop: mip_levels - 1 must not wrap.
        it->second.first_resident_mip =
            it->second.mip_levels <= 1U ? 0U : std::min(mip, it->second.mip_levels - 1U);
    }
}

std::optional<ResidencyEntry> ResidencyController::get(std::uint64_t handle) const noexcept {
    std::lock_guard lock(mutex_);
    const auto it = entries_.find(handle);
    return it != entries_.end() ? std::optional<ResidencyEntry>(it->second) : std::nullopt;
}

EvictionPlan ResidencyController::plan_trim(
    std::uint64_t current_usage_bytes, std::uint64_t budget_bytes, double target_fill_ratio) const {
    EvictionPlan plan;
    if (budget_bytes == 0ULL) {
        return plan;
    }
    const auto target_bytes = static_cast<std::uint64_t>(static_cast<double>(budget_bytes) * target_fill_ratio);
    if (current_usage_bytes <= target_bytes) {
        return plan;
    }

    std::lock_guard lock(mutex_);
    std::vector<ResidencyEntry> candidates;
    std::unordered_map<std::uint32_t, std::uint64_t> heap_max_frame;
    std::unordered_map<std::uint32_t, bool> heap_pinned;
    std::unordered_map<std::uint32_t, std::uint64_t> heap_total_bytes;

    for (const auto& [_, e] : entries_) {
        if (!e.resident) {
            continue;
        }
        if (e.heap_index != std::numeric_limits<std::uint32_t>::max()) {
            heap_max_frame[e.heap_index] = std::max(heap_max_frame[e.heap_index], e.last_used_frame);
            heap_pinned[e.heap_index] = heap_pinned[e.heap_index] || e.pinned;
            heap_total_bytes[e.heap_index] += e.byte_size;
        } else if (!e.pinned) {
            candidates.push_back(e);
        }
        if (!e.pinned && e.mip_levels > 1U && e.first_resident_mip == 0U && e.kind == HeapKind::NonRtDsTextures) {
            plan.demote_mips_handles.push_back(e.handle);
        }
    }

    std::sort(candidates.begin(), candidates.end(),
              [](const ResidencyEntry& a, const ResidencyEntry& b) {
                  return a.last_used_frame < b.last_used_frame;
              });

    struct HeapCandidate {
        std::uint32_t index;
        std::uint64_t max_frame;
        std::uint64_t bytes;
    };
    std::vector<HeapCandidate> heap_candidates;
    for (const auto& [heap_idx, max_f] : heap_max_frame) {
        if (!heap_pinned[heap_idx]) {
            heap_candidates.push_back({heap_idx, max_f, heap_total_bytes[heap_idx]});
        }
    }
    std::sort(heap_candidates.begin(), heap_candidates.end(),
              [](const HeapCandidate& a, const HeapCandidate& b) { return a.max_frame < b.max_frame; });

    std::uint64_t projected = current_usage_bytes;
    std::size_t ci = 0;
    std::size_t hi = 0;
    while (projected > target_bytes && (ci < candidates.size() || hi < heap_candidates.size())) {
        const bool pick_heap =
            hi < heap_candidates.size() &&
            (ci >= candidates.size() || heap_candidates[hi].max_frame <= candidates[ci].last_used_frame);
        if (pick_heap) {
            plan.evict_heap_indices.push_back(heap_candidates[hi].index);
            const std::uint64_t freed = heap_candidates[hi].bytes;
            projected = projected > freed ? (projected - freed) : 0ULL;
            ++hi;
        } else {
            plan.evict_resource_handles.push_back(candidates[ci].handle);
            const std::uint64_t freed = candidates[ci].byte_size;
            projected = projected > freed ? (projected - freed) : 0ULL;
            ++ci;
        }
    }
    return plan;
}

std::size_t ResidencyController::resident_count() const noexcept {
    std::lock_guard lock(mutex_);
    std::size_t n = 0U;
    for (const auto& [_, e] : entries_) {
        if (e.resident) {
            ++n;
        }
    }
    return n;
}

std::size_t ResidencyController::evicted_count() const noexcept {
    std::lock_guard lock(mutex_);
    std::size_t n = 0U;
    for (const auto& [_, e] : entries_) {
        if (!e.resident) {
            ++n;
        }
    }
    return n;
}

std::size_t ResidencyController::mip_clamped_count() const noexcept {
    std::lock_guard lock(mutex_);
    std::size_t n = 0U;
    for (const auto& [_, e] : entries_) {
        if (e.first_resident_mip > 0U) {
            ++n;
        }
    }
    return n;
}

} // namespace project6::rhi

#include "project6/memory_contracts.hpp"
#include "project6/rhi.hpp"
#include "project6/vram_manager.hpp"
#include "../src/d3d12_copy_test_hooks.hpp"

#include <windows.h>
#include <d3d12.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace project6::rhi;

void require(bool cond, const char* msg) {
    if (!cond) {
        throw std::runtime_error(msg);
    }
}

template <typename Fn>
void require_throws(const char* msg, Fn&& fn) {
    try {
        fn();
    } catch (const std::exception&) {
        return;
    }
    throw std::runtime_error(msg);
}

void test_portable_vram_structures() {
    // 1. BoundedStagingRing wrap-around and contiguous reclamation.
    BoundedStagingRing ring(1024U);
    auto a = ring.try_reserve(400U, 16U, 1ULL, 0ULL);
    auto b = ring.try_reserve(400U, 16U, 2ULL, 0ULL);
    require(a.has_value() && a->offset == 0U && b.has_value() && b->offset == 400U,
            "Initial staging ring sequential offsets mismatch");
    // Remaining tail end is 224B; cannot fit 300B until fence 1 retires freeing [0, 400).
    require(!ring.try_reserve(300U, 16U, 3ULL, 0ULL).has_value(),
            "Staging ring allowed overflow past capacity");
    auto c = ring.try_reserve(300U, 16U, 3ULL, 1ULL);
    require(c.has_value() && c->offset == 0U,
            "Staging ring did not wrap contiguously to 0 after tail reclamation");
    // Now head=300, tail=400 -> middle gap [304, 400) has 96B available.
    auto d = ring.try_reserve(64U, 16U, 4ULL, 1ULL);
    require(d.has_value() && d->offset == 304U, "Staging ring middle gap allocation mismatch");
    require(!ring.try_reserve(64U, 16U, 5ULL, 1ULL).has_value(),
            "Staging ring must respect live tail boundary at offset 400");
    require(ring.retire(4ULL) == 3U && ring.used_bytes() == 0U, "Staging ring full retirement failed");

    // 2. Coalescing HeapSuballocator.
    HeapSuballocator sub(1024ULL * 1024ULL);
    const auto chunk = sub.add_chunk(HeapKind::NonRtDsTextures, 1024ULL * 1024ULL);
    require(chunk == 0U, "First chunk index mismatch");
    auto x = sub.try_allocate(HeapKind::NonRtDsTextures, 256ULL * 1024ULL, 65536ULL);
    auto y = sub.try_allocate(HeapKind::NonRtDsTextures, 256ULL * 1024ULL, 65536ULL);
    auto z = sub.try_allocate(HeapKind::NonRtDsTextures, 512ULL * 1024ULL, 65536ULL);
    require(x.has_value() && y.has_value() && z.has_value(), "Initial chunk suballocations failed");
    require(!sub.try_allocate(HeapKind::NonRtDsTextures, 65536ULL, 65536ULL).has_value(),
            "Full heap chunk should reject additional allocation");
    sub.free(*x);
    sub.free(*z);
    // Free Y between X and Z -> all three must coalesce back into a single 1 MiB block!
    sub.free(*y);
    auto full = sub.try_allocate(HeapKind::NonRtDsTextures, 1024ULL * 1024ULL, 65536ULL);
    require(full.has_value() && full->offset == 0ULL,
            "Coalescing free-list failed to merge adjacent freed blocks");
}

void test_heap_allocator_hardening() {
    // 1. Best fit preserves an exactly-sized range instead of eating the first larger one.
    HeapSuballocator fit(5ULL * 1024ULL * 1024ULL);
    (void)fit.add_chunk(HeapKind::Buffers, 5ULL * 1024ULL * 1024ULL);
    const auto a = fit.try_allocate(HeapKind::Buffers, 2ULL * 1024ULL * 1024ULL, 65536ULL);
    const auto b = fit.try_allocate(HeapKind::Buffers, 2ULL * 1024ULL * 1024ULL, 65536ULL);
    const auto c = fit.try_allocate(HeapKind::Buffers, 1ULL * 1024ULL * 1024ULL, 65536ULL);
    require(a && b && c, "Best-fit setup allocations failed");
    require(c->offset == 4ULL * 1024ULL * 1024ULL, "Best-fit setup offsets mismatch");
    fit.free(*a);  // frees [0, 2 MiB)
    fit.free(*c);  // frees [4 MiB, 5 MiB)
    const auto pick = fit.try_allocate(HeapKind::Buffers, 1ULL * 1024ULL * 1024ULL, 65536ULL);
    require(pick.has_value() && pick->offset == 4ULL * 1024ULL * 1024ULL,
            "Address-ordered best fit must choose the exactly-sized range, not the first larger one");
    require(fit.chunk_free_bytes(0U) == 2ULL * 1024ULL * 1024ULL &&
                fit.chunk_largest_free_bytes(0U) == 2ULL * 1024ULL * 1024ULL,
            "Per-chunk free statistics mismatch after best-fit placement");
    require(fit.total_free_bytes() == 2ULL * 1024ULL * 1024ULL &&
                fit.largest_free_block_bytes() == 2ULL * 1024ULL * 1024ULL &&
                fit.empty_chunk_count() == 0U,
            "Aggregate free statistics mismatch");

    // 2. Double free, overlapping free, out-of-chunk free and a bogus heap index are all rejected
    //    instead of corrupting the free list (which would hand live bytes to two resources).
    HeapSuballocator sub(1024ULL * 1024ULL);
    (void)sub.add_chunk(HeapKind::Buffers, 1024ULL * 1024ULL);
    const auto first = sub.try_allocate(HeapKind::Buffers, 65536ULL, 65536ULL);
    const auto second = sub.try_allocate(HeapKind::Buffers, 65536ULL, 65536ULL);
    require(first && second, "Hardening setup allocations failed");
    const auto free_before = sub.total_free_bytes();
    const auto allocated_before = sub.total_allocated_bytes();
    sub.free(*first);
    require_throws("HeapSuballocator accepted a double free", [&] { sub.free(*first); });
    require_throws("HeapSuballocator accepted a partially overlapping free", [&] {
        sub.free(SuballocationBlock{first->heap_index, first->offset + 32768ULL, 65536ULL});
    });
    require_throws("HeapSuballocator accepted a free past the chunk end", [&] {
        sub.free(SuballocationBlock{first->heap_index, 1024ULL * 1024ULL - 4096ULL, 8192ULL});
    });
    require_throws("HeapSuballocator accepted an unknown heap chunk index", [&] {
        sub.free(SuballocationBlock{first->heap_index + 7U, 0ULL, 4096ULL});
    });
    require(sub.total_free_bytes() == free_before + 65536ULL &&
                sub.total_allocated_bytes() == allocated_before - 65536ULL &&
                sub.live_allocation_count() == 1U,
            "Rejected frees must leave the allocator accounting untouched");
    sub.free(*second);
    require(sub.live_allocation_count() == 0U && sub.empty_chunk_count() == 1U &&
                sub.total_free_bytes() == 1024ULL * 1024ULL,
            "Fully returned chunk must coalesce back to one free range");
    require(sub.try_allocate(HeapKind::Buffers, 1024ULL * 1024ULL, 65536ULL).has_value(),
            "Coalesced chunk must accept a full-size allocation again");
}

void test_heap_size_classes() {
    HeapSuballocator sub(4ULL * 1024ULL * 1024ULL);
    const auto classes = sub.size_classes();
    require(classes[0] == 256ULL * 1024ULL && classes[1] == 1024ULL * 1024ULL &&
                classes[2] == 4ULL * 1024ULL * 1024ULL && classes[3] == 16ULL * 1024ULL * 1024ULL,
            "Size-class ladder around a 4 MiB default chunk mismatch");
    require(sub.suggest_chunk_bytes(65536ULL, 65536ULL) == 256ULL * 1024ULL,
            "A 64 KiB request must select the smallest class");
    require(sub.suggest_chunk_bytes(300ULL * 1024ULL, 65536ULL) == 1024ULL * 1024ULL,
            "A request between classes must round up to the next class");
    require(sub.suggest_chunk_bytes(3ULL * 1024ULL * 1024ULL, 65536ULL) == 4ULL * 1024ULL * 1024ULL,
            "A 3 MiB request must select the 4 MiB class");
    require(sub.suggest_chunk_bytes(5ULL * 1024ULL * 1024ULL, 65536ULL) == 16ULL * 1024ULL * 1024ULL,
            "A request above the middle classes must select the largest class");
    require(sub.suggest_chunk_bytes(20ULL * 1024ULL * 1024ULL, 65536ULL) == 20ULL * 1024ULL * 1024ULL,
            "A request above every class must get a dedicated chunk sized to it");
    require(sub.suggest_chunk_bytes(65536ULL, 2ULL * 1024ULL * 1024ULL) == 4ULL * 1024ULL * 1024ULL,
            "A large required alignment must raise the selected class");
    for (const auto cls : classes) {
        require(cls % 65536ULL == 0ULL, "Every size class must be a placement-alignment multiple");
    }

    // A small allocation lands in the small class chunk instead of the default chunk.
    const auto small_class = sub.suggest_chunk_bytes(65536ULL, 65536ULL);
    const auto small_index = sub.add_chunk(HeapKind::NonRtDsTextures, small_class);
    require(sub.size_class_bytes(small_index) == small_class, "Chunk size class not recorded");
    const auto small_block = sub.try_allocate(HeapKind::NonRtDsTextures, 65536ULL, 65536ULL);
    require(small_block.has_value() && small_block->heap_index == small_index,
            "A 64 KiB allocation must land in the 256 KiB class chunk");
    const auto stats = sub.size_class_stats();
    require(stats.size() == HeapSuballocator::kSizeClassCount,
            "Without a dedicated chunk there must be exactly one entry per class");
    require(stats[0].class_bytes == small_class && stats[0].chunk_count == 1U &&
                stats[0].capacity_bytes == small_class && stats[0].allocated_bytes == 65536ULL &&
                stats[0].free_bytes == small_class - 65536ULL,
            "Per-class small-chunk accounting mismatch");

    // An oversized request gets its own dedicated (class 0) chunk that still fits it exactly.
    const auto dedicated_size = sub.suggest_chunk_bytes(20ULL * 1024ULL * 1024ULL, 65536ULL);
    const auto dedicated_index = sub.add_chunk(HeapKind::Buffers, dedicated_size);
    require(sub.size_class_bytes(dedicated_index) == 0ULL,
            "An oversized chunk must be reported as dedicated, not as a class");
    const auto dedicated_block = sub.try_allocate(HeapKind::Buffers, 20ULL * 1024ULL * 1024ULL, 65536ULL);
    require(dedicated_block.has_value() && dedicated_block->heap_index == dedicated_index,
            "An oversized allocation must fit its dedicated chunk");
    const auto with_dedicated = sub.size_class_stats();
    require(with_dedicated.size() == HeapSuballocator::kSizeClassCount + 1U,
            "A dedicated chunk must add one class-0 statistics entry");
    require(with_dedicated.back().class_bytes == 0ULL && with_dedicated.back().chunk_count == 1U &&
                with_dedicated.back().capacity_bytes == dedicated_size &&
                with_dedicated.back().allocated_bytes == 20ULL * 1024ULL * 1024ULL,
            "Dedicated chunk accounting mismatch");
    for (const auto& entry : with_dedicated) {
        require(entry.allocated_bytes + entry.free_bytes == entry.capacity_bytes,
                "Every size-class entry must reconcile allocated + free to capacity");
    }
}

void test_empty_chunk_reclamation() {
    HeapSuballocator sub(256ULL * 1024ULL);
    const auto chunk_bytes = sub.suggest_chunk_bytes(65536ULL, 65536ULL);
    require(chunk_bytes == 65536ULL, "A 64 KiB request must select the 64 KiB class");
    const auto chunk = sub.add_chunk(HeapKind::Buffers, chunk_bytes);
    const auto block = sub.try_allocate(HeapKind::Buffers, 65536ULL, 65536ULL);
    require(block.has_value() && block->heap_index == chunk, "Reclamation setup allocation failed");
    sub.set_chunk_quiescence(chunk, 3ULL, 4ULL);  // Ignored: the chunk still has a live allocation.
    require(sub.reclaimable_chunks(1000ULL, 1000ULL).empty(),
            "A chunk with a live allocation must never be reclaimable");

    const auto freed = sub.free(*block);
    require(freed.chunk_became_empty && freed.heap_index == chunk,
            "Freeing the last block must report that its chunk became empty");
    require(sub.reclaimable_chunks(1000ULL, 1000ULL).empty(),
            "An empty chunk without a quiescence proof must not be reclaimable");

    sub.set_chunk_quiescence(chunk, 7ULL, 9ULL);
    require(sub.reclaimable_chunks(6ULL, 9ULL).empty(),
            "A copy-only proof must withhold reclamation until the direct queue catches up");
    require(sub.reclaimable_chunks(7ULL, 8ULL).empty(),
            "A direct-only proof must withhold reclamation until the copy queue catches up");
    require(sub.reclaimable_chunks(7ULL, 9ULL).size() == 1U,
            "Both queues passing the snapshot must allow reclamation");
    require(sub.pending_reclaim_chunk_count() == 1U, "Pending reclamation count mismatch");

    require(sub.retire_chunk(chunk) == chunk_bytes, "Retiring the empty chunk must report its capacity");
    require(sub.chunk_count() == 0U && sub.reclaimed_chunk_count() == 1U &&
                sub.total_reclaimed_bytes() == chunk_bytes && sub.total_chunk_bytes() == 0ULL &&
                sub.total_allocated_bytes() == 0ULL && sub.total_free_bytes() == 0ULL,
            "Retired chunk accounting mismatch");
    require(sub.reclaimable_chunks(1000ULL, 1000ULL).empty(), "A retired chunk must not be reclaimed twice");
    require(sub.retire_chunk(chunk) == 0ULL, "Retiring a retired chunk must be a no-op");

    // A chunk with a live allocation cannot be retired, and its quiescence proof is ignored.
    const auto live_chunk = sub.add_chunk(HeapKind::Buffers, chunk_bytes);
    const auto live = sub.try_allocate(HeapKind::Buffers, 65536ULL, 65536ULL);
    require(live.has_value() && live->heap_index == live_chunk, "Second reclamation chunk setup failed");
    sub.set_chunk_quiescence(live_chunk, 1ULL, 1ULL);
    require(sub.reclaimable_chunks(1000ULL, 1000ULL).empty(),
            "A non-empty chunk must ignore quiescence proofs");
    require_throws("retiring a chunk that still has a live allocation", [&] {
        (void)sub.retire_chunk(live_chunk);
    });
    require(sub.total_allocated_bytes() + sub.total_free_bytes() == sub.total_chunk_bytes(),
            "Heap accounting identity must survive a rejected retirement");
}

void test_dirty_region_tracker() {
    project6::memory::DirtyRegionTracker dirty;
    dirty.mark(64U, 16U, 1024U);
    dirty.mark(0U, 32U, 1024U);
    require(dirty.ranges().size() == 2U && dirty.dirty_bytes() == 48U,
            "Disjoint dirty ranges must stay separate");
    dirty.mark(32U, 16U, 1024U);
    require(dirty.ranges().size() == 2U && dirty.dirty_bytes() == 64U,
            "Adjacent dirty range must not merge across a gap");
    dirty.mark(48U, 16U, 1024U);
    require(dirty.ranges().size() == 1U && dirty.dirty_bytes() == 80U &&
                dirty.lowest_offset() == 0U && dirty.highest_offset() == 80U,
            "Contiguous writes must coalesce into a single dirty range");
    dirty.mark(1000U, 24U, 1024U);
    require(dirty.highest_offset() == 1024U && dirty.dirty_bytes() == 104U,
            "Dirty range touching the buffer end must clamp exactly");
    require_throws("DirtyRegionTracker accepted a range past the buffer", [&] {
        dirty.mark(1020U, 8U, 1024U);
    });
    dirty.mark(0U, 0U, 1024U);
    require(dirty.dirty_bytes() == 104U, "Zero-length dirty mark must be a no-op");
    dirty.clear();
    require(dirty.empty() && dirty.clear_count() == 1U, "Dirty clear must reset the ranges");
    dirty.clear();
    require(dirty.clear_count() == 1U, "A second clear without writes must not advance the count");
    dirty.mark_all(64U);
    require(dirty.dirty_bytes() == 64U, "mark_all must cover exactly the buffer");
}

void test_cpu_owned_memory() {
    project6::memory::CpuOwnedMemory memory(100000U, 2ULL * 1024ULL * 1024ULL, true);
    require(!memory.empty() && memory.size() == 100000U && memory.data() != nullptr,
            "CpuOwnedMemory did not expose the requested bytes");
    require(reinterpret_cast<std::uintptr_t>(memory.data()) % (2ULL * 1024ULL * 1024ULL) == 0ULL,
            "CpuOwnedMemory did not honour the requested alignment");
    require(memory.guarded() && memory.alignment() == 2ULL * 1024ULL * 1024ULL,
            "CpuOwnedMemory did not report its guard page and alignment");
    std::memset(memory.data(), 0x5A, memory.size());
    require(memory.span().size() == memory.size() &&
                memory.span().front() == std::byte{0x5A} &&
                memory.span().back() == std::byte{0x5A},
            "CpuOwnedMemory bytes are not directly dereferenceable");

    // The page after the committed window must be a guard/no-access page, not more writable memory.
    MEMORY_BASIC_INFORMATION info{};
    const auto committed = (memory.size() + 4095U) & ~static_cast<std::size_t>(4095U);
    require(VirtualQuery(memory.data() + committed, &info, sizeof(info)) == sizeof(info),
            "VirtualQuery failed for the CpuOwnedMemory guard page");
    require((info.Protect & PAGE_GUARD) != 0U || info.Protect == PAGE_NOACCESS,
            "CpuOwnedMemory overrun guard page is missing");

    project6::memory::CpuOwnedMemory moved(std::move(memory));
    require(memory.empty() && !moved.empty() && moved.size() == 100000U,
            "CpuOwnedMemory move must transfer ownership cleanly");
    moved.reset();
    require(moved.empty() && moved.data() == nullptr, "CpuOwnedMemory reset must release the reservation");
    require_throws("CpuOwnedMemory accepted a zero size", [] {
        project6::memory::CpuOwnedMemory bad(0U);
    });
    require_throws("CpuOwnedMemory accepted a non-power-of-two alignment", [] {
        project6::memory::CpuOwnedMemory bad(4096U, 3000U);
    });
}

void test_empty_chunk_reclamation_after_gpu_work(Adapter adapter) {
    DeviceOptions opts;
    opts.staging_ring_bytes = 256ULL * 1024ULL;
    opts.heap_chunk_bytes = 256ULL * 1024ULL;
    Device dev(adapter, opts);

    auto rt = dev.create_texture2d(128U, 128U, TextureFormat::Rgba8Unorm, TextureUsage::RenderTarget, 1U);
    auto small_texture = dev.create_texture2d(128U, 128U, TextureFormat::Rgba8Unorm, TextureUsage::Sampled, 1U);
    const auto with_small = dev.memory_stats();
    require(!with_small.heap_size_classes.empty(), "Device statistics must report chunk size classes");
    std::uint64_t smallest_used_class = 0ULL;
    for (const auto& entry : with_small.heap_size_classes) {
        require(entry.allocated_bytes + entry.free_bytes == entry.capacity_bytes,
                "Device size-class statistics must reconcile allocated + free to capacity");
        if (entry.chunk_count != 0U && entry.class_bytes != 0U &&
            (smallest_used_class == 0ULL || entry.class_bytes < smallest_used_class)) {
            smallest_used_class = entry.class_bytes;
        }
    }
    require(smallest_used_class != 0ULL && smallest_used_class <= 1024ULL * 1024ULL,
            "A 64 KiB resource must land in a small chunk class, not a full default chunk");

    std::vector<std::byte> small_pixels(128U * 128U * 4U, std::byte{0x3C});
    dev.upload(small_texture, small_pixels);

    // Outstanding GPU work submitted *before* the chunk empties: a 32 MiB upload that is left in
    // flight on the COPY queue.
    auto big = dev.create_texture2d(2048U, 4096U, TextureFormat::Rgba8Unorm, TextureUsage::Sampled, 1U);
    std::vector<std::byte> big_pixels(2048U * 4096U * 4U, std::byte{0x7E});
    dev.enqueue_upload(big, big_pixels);

    const auto chunks_before = dev.memory_stats().heap_chunk_count;
    {
        // The transient's own fences are complete, so its block returns immediately and the chunk
        // empties while the big copy is still outstanding on the copy queue.
        auto transient = std::move(small_texture);
    }
    require(dev.reclaim_empty_heap_chunks() == 0U,
            "An empty chunk must not be returned to the driver while submitted GPU work is outstanding");
    dev.wait_idle();
    const auto reclaimed_now = dev.reclaim_empty_heap_chunks();
    require(reclaimed_now >= 1U, "A quiescent empty chunk must be returned to the driver once the GPU work completes");

    const auto reclaimed = dev.memory_stats();
    require(reclaimed.heap_chunk_count == chunks_before - reclaimed_now,
            "Reclaimed chunks must leave the live heap count");
    require(reclaimed.heap_reclaimed_chunk_count >= 1U &&
                reclaimed.heap_reclaimed_bytes >= 64ULL * 1024ULL,
            "Reclaimed chunk capacity must be reported");
    require(reclaimed.heap_allocated_bytes + reclaimed.heap_free_bytes == reclaimed.heap_capacity_bytes,
            "Heap accounting identity must hold after reclamation");
    require(reclaimed.heap_pending_reclaim_chunk_count <= reclaimed.heap_chunk_count,
            "Pending reclamation must not exceed the live heap count");
    dev.wait_idle();
    require(dev.reclaim_empty_heap_chunks() == 0U, "Reclamation must be idempotent");
}

void test_mapped_memory_contract(Adapter adapter) {
    DeviceOptions opts;
    opts.staging_ring_bytes = 256ULL * 1024ULL;
    Device dev(adapter, opts);

    auto mapped = dev.create_mapped_upload_buffer(4096U);
    require(mapped.persistent_upload() && mapped.size() == 4096U && mapped.data() != nullptr,
            "A mapped upload buffer must expose one persistent CPU pointer");
    require(mapped.flush_generation() == 0ULL && mapped.pending_dirty_bytes() == 0U,
            "A fresh mapped buffer must have no pending dirty bytes");
    for (std::size_t base = 0; base < mapped.size(); base += 64U) {
        for (std::size_t i = 0; i < 64U; ++i) {
            mapped.data()[base + i] = static_cast<std::byte>((base + i) & 0xFFU);
        }
        mapped.mark_dirty(base, 64U);
    }
    require(mapped.pending_dirty_bytes() == 4096U && mapped.lowest_dirty_offset() == 0U &&
                mapped.highest_dirty_offset() == 4096U,
            "Per-field dirty writes must coalesce to the whole buffer");
    require(mapped.flush() == 1ULL && mapped.pending_dirty_bytes() == 0U &&
                mapped.flush_generation() == 1ULL,
            "Flushing must clear the dirty ranges and advance the generation exactly once");
    require(mapped.flush() == 1ULL, "Flushing without new writes must not advance the generation");

    // The GPU must see exactly the bytes the CPU wrote through the persistent pointer.
    const auto seen = dev.readback(mapped, 0U, 4096U);
    require(seen.size() == 4096U, "Mapped buffer readback size mismatch");
    for (std::size_t i = 0; i < seen.size(); ++i) {
        require(seen[i] == static_cast<std::byte>(i & 0xFFU), "GPU did not observe the CPU-written mapped bytes");
    }

    auto readback_mapping = dev.create_mapped_readback_buffer(256U);
    require(!readback_mapping.persistent_upload() && readback_mapping.size() == 256U &&
                readback_mapping.data() != nullptr,
            "A mapped readback buffer must be CPU-readable in place");
    require_throws("A readback mapping must not track CPU writes", [&] {
        readback_mapping.mark_dirty(0U, 4U);
    });
    require_throws("A mapped buffer must reject an out-of-range dirty mark", [&] {
        mapped.mark_dirty(4092U, 8U);
    });
    require_throws("A zero-byte mapped buffer must be rejected", [&] {
        (void)dev.create_mapped_upload_buffer(0U);
    });

    // The persistent staging ring is real local memory and must be part of the reported usage even
    // when DXGI has not accounted for it yet.
    const auto stats = dev.memory_stats();
    require(stats.local_usage_bytes >= stats.staging_ring_capacity_bytes,
            "Reported local usage must cover at least the persistent staging ring");
}

void test_async_copy_ring_and_eviction(Adapter adapter) {
    // Use small staging ring (256 KiB) and 2 MiB heap chunks to exercise wrap-around & multi-chunk eviction cleanly.
    DeviceOptions opts;
    opts.staging_ring_bytes = 256ULL * 1024ULL;
    opts.heap_chunk_bytes = 2ULL * 1024ULL * 1024ULL;
    opts.enable_heap_suballocation = true;
    Device dev(adapter, opts);

    // 1. Stream 24 x 64 KiB (128x128 RGBA8) textures asynchronously (1.5 MiB > 256 KiB ring!).
    constexpr std::uint32_t w = 128U;
    constexpr std::uint32_t h = 128U;
    std::vector<Device::Texture2D> streamed;
    streamed.reserve(24);
    for (std::uint32_t i = 0; i < 24U; ++i) {
        auto tex = dev.create_texture2d(w, h, TextureFormat::Rgba8Unorm, TextureUsage::Sampled, 3U);
        std::vector<std::byte> pixels(w * h * 4U);
        for (std::size_t p = 0; p < pixels.size(); p += 4U) {
            pixels[p + 0] = static_cast<std::byte>((i * 11U) & 0xFFU);
            pixels[p + 1] = static_cast<std::byte>((i * 29U) & 0xFFU);
            pixels[p + 2] = static_cast<std::byte>((i * 47U) & 0xFFU);
            pixels[p + 3] = std::byte{255};
        }
        dev.enqueue_upload(tex, pixels, 0U);
        streamed.push_back(std::move(tex));
    }

    auto rt = dev.create_texture2d(w, h, TextureFormat::Rgba8Unorm, TextureUsage::RenderTarget, 1U);
    // Blit texture 0 and texture 23 (async COPY queue -> Direct GPU-side fence Wait!).
    dev.blit(streamed[0], rt);
    const auto out0 = dev.readback(rt, 0U);
    require(out0[0] == std::byte{0} && out0[2] == std::byte{0} && out0[3] == std::byte{255},
            "Async uploaded streamed[0] blit output mismatch");

    dev.blit(streamed[23], rt);
    const auto out23 = dev.readback(rt, 0U);
    require(out23[0] == static_cast<std::byte>((23U * 11U) & 0xFFU) &&
                out23[1] == static_cast<std::byte>((23U * 29U) & 0xFFU) &&
                out23[2] == static_cast<std::byte>((23U * 47U) & 0xFFU),
            "Async uploaded streamed[23] blit output mismatch");

    const auto mid_stats = dev.memory_stats();
    require(mid_stats.staging_fallback_allocations == 0ULL,
            "Staging ring unexpectedly fell back to per-upload committed allocations");
    require(mid_stats.staging_ring_reused_allocations >= 24ULL,
            "Expected staging ring reuse across all 24 streamed uploads");
    require(mid_stats.copy_queue_submissions >= 24ULL,
            "Expected dedicated COPY queue submissions");
    require(mid_stats.placed_resource_count >= 25U && mid_stats.heap_chunk_count >= 2U,
            "Expected placed suballocated ID3D12Heap resources across multiple chunks");
    require(mid_stats.heap_allocated_bytes + mid_stats.heap_free_bytes == mid_stats.heap_capacity_bytes &&
                mid_stats.heap_largest_free_block_bytes <= mid_stats.heap_free_bytes &&
                mid_stats.empty_heap_chunk_count <= mid_stats.heap_chunk_count,
            "Reported heap accounting must reconcile against the reserved chunk capacity");

    // 2. Simulate 4 GB VRAM budget pressure -> cold heap Evict + mip-tail clamping + hot MakeResident promotion.
    dev.advance_frame();
    dev.advance_frame();
    // Pin RT and keep last texture freshly touched on newer frame while streamed[0] stays cold at frame 1.
    dev.set_texture_pinned(rt, true);
    dev.touch_resource(streamed.back());

    // Trim aggressively (budget = 256 KiB) so cold chunks are genuinely evicted via
    // ID3D12Device::Evict. The budget is tight because size classes give these 64 KiB resources
    // 128 KiB chunks instead of one full 2 MiB default chunk each.
    const std::size_t evicted = dev.trim_vram_to_budget(256ULL * 1024ULL);
    require(evicted >= 1U, "Expected cold VRAM heap eviction under simulated tight budget");

    const auto post_trim_stats = dev.memory_stats();
    require(post_trim_stats.eviction_count >= 1ULL &&
                post_trim_stats.evicted_resource_count >= 1U &&
                post_trim_stats.mip_clamped_texture_count >= 1U,
            "Expected LRU eviction and multi-mip residency clamp metrics");
    require(!dev.is_texture_resident(streamed[0]),
            "Cold texture in earliest heap chunk should be evicted");
    require(dev.texture_first_resident_mip(streamed[0]) > 0U,
            "Cold multi-mip texture should record mip-tail demotion under budget pressure");
    require(dev.is_texture_resident(rt),
            "Pinned render target must remain resident under eviction");

    // Re-using evicted cold texture must cleanly promote via MakeResident and still preserve contents!
    dev.blit(streamed[0], rt);
    const auto promoted_out = dev.readback(rt, 0U);
    require(promoted_out == out0, "Re-promoted evicted texture lost contents");
    require(dev.is_texture_resident(streamed[0]) && dev.memory_stats().promotion_count >= 1ULL,
            "Evicted texture must be promoted via MakeResident on access");

    // 3. A resource destroyed while a COPY-queue upload is still in flight must stay alive until
    //    that submission completes, then return its placed block to the suballocator.
    const auto before_release = dev.memory_stats().heap_allocated_bytes;
    {
        auto transient = dev.create_texture2d(w, h, TextureFormat::Rgba8Unorm, TextureUsage::Sampled, 1U);
        const std::vector<std::byte> pixels(w * h * 4U, std::byte{0x5A});
        dev.enqueue_upload(transient, pixels, 0U);
    }
    require(dev.memory_stats().heap_allocated_bytes == before_release,
            "Destroying an in-flight async upload must retire its fence and reclaim its placed block");
}

void test_mip_eviction_reclaims_memory(Adapter adapter) {
    DeviceOptions opts;
    opts.staging_ring_bytes = 256ULL * 1024ULL;
    opts.heap_chunk_bytes = 2ULL * 1024ULL * 1024ULL;
    opts.enable_heap_suballocation = true;
    Device dev(adapter, opts);

    constexpr std::uint32_t width = 256U;
    constexpr std::uint32_t height = 256U;
    constexpr std::uint32_t total_mips = 9U;  // 256,128,64,32,16,8,4,2,1
    constexpr std::uint32_t head_mips = 3U;   // 256,128,64 in the evictable resource
    auto texture = dev.create_streaming_texture2d(width, height, TextureFormat::Rgba8Unorm,
                                                 head_mips, total_mips);
    require(texture.mip_levels() == total_mips && texture.resident_mip_count() == head_mips &&
                texture.high_mips_resident() && texture.high_mip_bytes() > 0ULL,
            "Streaming texture must start with a resident high-resolution resource");

    // Each mip gets its own uniform color so a readback proves which mip was read.
    const auto fill_mip = [](std::uint32_t mip) {
        const std::uint32_t mip_width = std::max(1U, 256U >> mip);
        const std::uint32_t mip_height = std::max(1U, 256U >> mip);
        std::vector<std::byte> pixels(static_cast<std::size_t>(mip_width) * mip_height * 4U);
        for (std::size_t p = 0; p < pixels.size(); p += 4U) {
            pixels[p + 0] = static_cast<std::byte>(16U + mip);
            pixels[p + 1] = static_cast<std::byte>(16U + mip);
            pixels[p + 2] = static_cast<std::byte>(16U + mip);
            pixels[p + 3] = static_cast<std::byte>(255U);
        }
        return pixels;
    };
    const auto require_uniform = [](const std::vector<std::byte>& pixels, std::uint32_t level,
                                    const char* msg) {
        const auto expected = static_cast<std::byte>(16U + level);
        require(!pixels.empty() && pixels.size() % 4U == 0U, msg);
        for (std::size_t p = 0; p < pixels.size(); p += 4U) {
            if (pixels[p] != expected || pixels[p + 1] != expected || pixels[p + 2] != expected ||
                pixels[p + 3] != std::byte{255}) {
                throw std::runtime_error(msg);
            }
        }
    };

    for (std::uint32_t mip = 0; mip < total_mips; ++mip) {
        dev.upload(texture, fill_mip(mip), mip);
    }
    require_uniform(dev.readback(texture, 0U), 0U, "Resident mip 0 readback mismatch");
    require_uniform(dev.readback(texture, total_mips - 1U), total_mips - 1U,
                    "Mip tail readback mismatch before eviction");
    require_throws("A resident high-resolution resource cannot be promoted again",
                   [&] { (void)dev.promote_texture_mips(texture); });

    const auto before = dev.memory_stats();
    const std::uint64_t high_bytes = texture.high_mip_bytes();
    require(before.mip_streaming_texture_count == 1U && high_bytes > 0ULL,
            "Streaming texture must be reported in MemoryStats");

    // Leave COPY work on a high-resolution mip in flight. Logical eviction must
    // take effect while the original upload retains its target allocation.
    dev.enqueue_upload(texture, fill_mip(1U), 1U);
    const std::uint64_t reclaimed = dev.evict_texture_mips(texture);
    require(reclaimed == high_bytes,
            "Evicting the high-resolution mips must report exactly the bytes it released");
    require(!texture.high_mips_resident() && texture.resident_mip_count() == 0U &&
                texture.high_mip_bytes() == 0ULL,
            "Evicted streaming texture must report no high-resolution mips");
    require(dev.texture_first_resident_mip(texture) == head_mips,
            "Eviction must move the first resident mip to the tail base");
    require(!dev.is_texture_resident(texture),
            "A texture whose high-resolution resource is evicted is not fully resident");

    const auto scheduled = dev.memory_stats();
    require(scheduled.mip_evicted_texture_count == 1U && scheduled.mip_reclaimed_bytes == reclaimed,
            "Mip eviction statistics must record the bytes scheduled for retirement");
    require(scheduled.heap_allocated_bytes + scheduled.heap_free_bytes == scheduled.heap_capacity_bytes,
            "Heap accounting must stay exact while an eviction is pending");
    dev.wait_idle();
    const auto after = dev.memory_stats();
    require(after.mip_evicted_texture_count == 1U && after.mip_reclaimed_bytes == reclaimed,
            "Mip eviction statistics must record the reclaimed bytes");
    require(after.heap_allocated_bytes + reclaimed == before.heap_allocated_bytes,
            "Evicted high-resolution bytes must leave heap_allocated_bytes");
    require(after.heap_allocated_bytes + after.heap_free_bytes == after.heap_capacity_bytes,
            "Heap accounting must stay exact across a mip eviction");

    // The tail is what keeps the texture sampleable, and it is real retained memory.
    require_uniform(dev.readback(texture, total_mips - 1U), total_mips - 1U,
                    "Mip tail must survive eviction of the high-resolution mips");
    require_throws("Reading an evicted high-resolution mip must fail instead of touching freed memory",
                   [&] { (void)dev.readback(texture, 1U); });
    require_throws("Evicting an already-evicted texture must be rejected",
                   [&] { (void)dev.evict_texture_mips(texture); });
    require_throws("Raising the first resident mip needs a promotion and a re-upload",
                   [&] { dev.set_texture_first_resident_mip(texture, 0U); });

    // Sampling an evicted texture clamps to the tail instead of dereferencing the freed resource.
    auto target = dev.create_rgba8_texture(32U, 32U, TextureUsage::RenderTarget);
    BlitOptions clamped_options;
    clamped_options.source_mip = 0U;
    dev.blit(texture, target, clamped_options);  // tail mip 0 == global mip 3
    require_uniform(dev.readback(target, 0U), head_mips,
                    "Blit of an evicted texture must sample the resident tail mip");
    require(dev.memory_stats().mip_clamped_blit_count == 1ULL,
            "Tail sampling must be reported as a clamped blit");

    // Promotion reallocates the resource with undefined contents; the caller re-uploads.
    const auto promoted_before = dev.memory_stats().heap_allocated_bytes;
    const std::uint64_t restored = dev.promote_texture_mips(texture);
    require(restored > 0ULL && texture.high_mips_resident() &&
                texture.resident_mip_count() == head_mips &&
                dev.texture_first_resident_mip(texture) == 0U,
            "Promotion must restore the high-resolution mip resource");
    const auto promoted = dev.memory_stats();
    require(promoted.mip_promotion_count == 1ULL && promoted.mip_evicted_texture_count == 0U,
            "Promotion statistics must clear the evicted count");
    require(promoted.heap_allocated_bytes == promoted_before + restored,
            "Promotion must re-reserve the high-resolution bytes in heap_allocated_bytes");
    require(promoted.heap_allocated_bytes + promoted.heap_free_bytes == promoted.heap_capacity_bytes,
            "Heap accounting must stay exact across a mip promotion");

    dev.upload(texture, fill_mip(0U), 0U);
    require_uniform(dev.readback(texture, 0U), 0U, "Re-promoted mip 0 readback mismatch");

    // Demoting through the residency API is a real eviction for a streaming texture.
    dev.set_texture_first_resident_mip(texture, 5U);
    require(!texture.high_mips_resident() && dev.texture_first_resident_mip(texture) == 5U,
            "set_texture_first_resident_mip must evict and record the tail-relative mip");
    auto demoted_target = dev.create_rgba8_texture(8U, 8U, TextureUsage::RenderTarget);
    dev.blit(texture, demoted_target, clamped_options);
    require_uniform(dev.readback(demoted_target, 0U), 5U,
                    "Blit must clamp to the mip recorded by the residency API");

    const auto final_stats = dev.memory_stats();
    require(final_stats.heap_allocated_bytes + final_stats.heap_free_bytes ==
                final_stats.heap_capacity_bytes,
            "Heap accounting must stay exact after residency-driven eviction");
    require(final_stats.mip_reclaimed_bytes == reclaimed + high_bytes,
            "Every eviction must be counted in mip_reclaimed_bytes");
}

// Eviction must not disturb work that was already submitted, and it must not
// wait for unrelated queue work. A draw recorded before eviction samples the
// old high-resolution backing; a draw submitted after eviction samples the
// resident tail. The old allocation leaves heap accounting only after the
// fences that reference it complete.
void test_deferred_eviction_lifetime(Adapter adapter) {
    DeviceOptions opts;
    opts.staging_ring_bytes = 256ULL * 1024ULL;
    opts.heap_chunk_bytes = 2ULL * 1024ULL * 1024ULL;
    opts.enable_heap_suballocation = true;
    Device dev(adapter, opts);

    constexpr std::uint32_t dim = 256U;
    constexpr std::uint32_t total_mips = 9U;
    constexpr std::uint32_t head_mips = 3U;
    auto texture = dev.create_streaming_texture2d(dim, dim, TextureFormat::Rgba8Unorm,
                                                 head_mips, total_mips);
    const auto make_mip = [](std::uint32_t value, std::uint32_t mip) {
        const std::uint32_t mip_width = std::max(1U, 256U >> mip);
        const std::uint32_t mip_height = std::max(1U, 256U >> mip);
        std::vector<std::byte> pixels(static_cast<std::size_t>(mip_width) * mip_height * 4U);
        for (std::size_t p = 0; p < pixels.size(); p += 4U) {
            pixels[p + 0] = static_cast<std::byte>(value);
            pixels[p + 1] = static_cast<std::byte>(value);
            pixels[p + 2] = static_cast<std::byte>(value);
            pixels[p + 3] = std::byte{255};
        }
        return pixels;
    };
    const auto require_value = [](const std::vector<std::byte>& pixels, std::uint32_t value,
                                 const char* msg) {
        const auto expected = static_cast<std::byte>(value);
        require(!pixels.empty() && pixels.size() % 4U == 0U, msg);
        for (std::size_t p = 0; p < pixels.size(); p += 4U) {
            if (pixels[p] != expected || pixels[p + 1] != expected || pixels[p + 2] != expected ||
                pixels[p + 3] != std::byte{255}) {
                throw std::runtime_error(msg);
            }
        }
    };

    for (std::uint32_t mip = 0; mip < total_mips; ++mip) {
        dev.upload(texture, make_mip(16U + mip, mip), mip);
    }

    // Submit a draw that samples the high-resolution head before eviction.
    auto target_before = dev.create_rgba8_texture(dim, dim, TextureUsage::RenderTarget);
    dev.blit(texture, target_before);

    // Leave unrelated COPY work in flight. 512 KiB is larger than the 256 KiB
    // staging ring, so it uses a dedicated staging object and stays pending.
    std::vector<std::byte> unrelated(512U * 1024U, std::byte{0x5a});
    auto unrelated_buffer = dev.create_buffer(unrelated.size());
    const auto copies_before = dev.memory_stats().copy_queue_submissions;
    dev.enqueue_upload(unrelated_buffer, 0, unrelated);
    require(dev.memory_stats().copy_queue_submissions == copies_before + 1ULL,
            "The unrelated upload did not submit COPY work");

    const auto before = dev.memory_stats();
    const std::uint64_t high_bytes = texture.high_mip_bytes();
    // Eviction returns while the draw and unrelated COPY work are still pending.
    const std::uint64_t reclaimed = dev.evict_texture_mips(texture);
    require(reclaimed == high_bytes && !texture.high_mips_resident(),
            "Eviction did not demote the high-resolution resource");
    require(dev.memory_stats().mip_evicted_texture_count == 1U,
            "Eviction was not recorded while its fences were pending");

    // The pre-eviction draw must still read the old head backing.
    require_value(dev.readback(target_before), 16U,
                  "A draw submitted before eviction lost the old texture backing");

    // The unrelated COPY work was not disturbed and still lands intact.
    dev.wait_idle();
    require(dev.readback(unrelated_buffer, 0, unrelated.size()) == unrelated,
            "Eviction disturbed unrelated COPY work");

    // Only after the fences complete does the old allocation leave accounting.
    const auto after = dev.memory_stats();
    require(after.heap_allocated_bytes + reclaimed == before.heap_allocated_bytes,
            "Deferred eviction did not release the old allocation bytes after completion");
    require(after.heap_allocated_bytes + after.heap_free_bytes == after.heap_capacity_bytes,
            "Heap accounting must stay exact after deferred eviction");
    require_value(dev.readback(texture, total_mips - 1U), 16U + total_mips - 1U,
                  "The resident tail was disturbed by deferred eviction");

    // A draw submitted after eviction samples the resident tail instead.
    auto target_after = dev.create_rgba8_texture(dim >> head_mips, dim >> head_mips,
                                                TextureUsage::RenderTarget);
    dev.blit(texture, target_after);
    require_value(dev.readback(target_after), 16U + head_mips,
                  "A draw submitted after eviction did not sample the resident tail");
    require(dev.memory_stats().mip_clamped_blit_count >= 1ULL,
            "Tail sampling after eviction was not reported as a clamped blit");
}

void test_async_texture_streaming(Adapter adapter) {
    DeviceOptions opts;
    opts.staging_ring_bytes = 256ULL * 1024ULL;
    opts.heap_chunk_bytes = 2ULL * 1024ULL * 1024ULL;
    opts.enable_heap_suballocation = true;
    Device dev(adapter, opts);

    constexpr std::uint32_t width = 256U;
    constexpr std::uint32_t height = 256U;
    constexpr std::uint32_t total_mips = 9U;
    constexpr std::uint32_t head_mips = 3U;
    auto texture = dev.create_streaming_texture2d(width, height, TextureFormat::Rgba8Unorm,
                                                 head_mips, total_mips);

    const auto make_mip = [](std::uint32_t value, std::uint32_t mip) {
        const std::uint32_t mip_width = std::max(1U, 256U >> mip);
        const std::uint32_t mip_height = std::max(1U, 256U >> mip);
        std::vector<std::byte> pixels(static_cast<std::size_t>(mip_width) * mip_height * 4U);
        for (std::size_t p = 0; p < pixels.size(); p += 4U) {
            pixels[p + 0] = static_cast<std::byte>(value);
            pixels[p + 1] = static_cast<std::byte>(value);
            pixels[p + 2] = static_cast<std::byte>(value);
            pixels[p + 3] = static_cast<std::byte>(255U);
        }
        return pixels;
    };
    const auto require_value = [](const std::vector<std::byte>& pixels, std::uint32_t value,
                                 const char* msg) {
        const auto expected = static_cast<std::byte>(value);
        require(!pixels.empty() && pixels.size() % 4U == 0U, msg);
        for (std::size_t p = 0; p < pixels.size(); p += 4U) {
            if (pixels[p] != expected || pixels[p + 3] != std::byte{255}) {
                throw std::runtime_error(msg);
            }
        }
    };

    std::vector<std::vector<std::byte>> level_data;
    for (std::uint32_t mip = 0; mip < total_mips; ++mip) {
        level_data.push_back(make_mip(16U + mip, mip));
        dev.upload(texture, level_data.back(), mip);
    }
    require_value(dev.readback(texture, 8U), 24U, "Initial tail readback mismatch");

    // Evict first: the streaming batch has to promote the high-resolution resource before copying.
    (void)dev.evict_texture_mips(texture);
    require(!texture.high_mips_resident() && dev.memory_stats().mip_evicted_texture_count == 1U,
            "Streaming test requires an evicted texture");

    std::vector<TextureMipUpload> batch;
    std::uint64_t expected_bytes = 0ULL;
    for (std::uint32_t mip = 0; mip < head_mips; ++mip) {
        level_data[mip] = make_mip(64U + mip, mip);
        batch.push_back(TextureMipUpload{mip, level_data[mip]});
        expected_bytes += level_data[mip].size();
    }
    const std::uint64_t fence = dev.stream_texture_mips(texture, batch);
    require(fence > 0ULL && texture.high_mips_resident(),
            "Streaming an evicted texture must promote it and return a COPY fence");
    require(dev.memory_stats().mip_promotion_count == 1ULL,
            "Streaming must promote an evicted high-resolution resource");

    // Waiting on the COPY fence alone must be enough to read the streamed bytes back.
    dev.wait_copy_fence(fence);
    require_value(dev.readback(texture, 0U), 64U, "Streamed mip 0 readback mismatch");
    require_value(dev.readback(texture, 1U), 65U, "Streamed mip 1 readback mismatch");
    require_value(dev.readback(texture, 2U), 66U, "Streamed mip 2 readback mismatch");

    auto stream_stats = dev.memory_stats();
    require(stream_stats.streamed_mip_count == 3ULL && stream_stats.streamed_bytes == expected_bytes,
            "Streaming statistics must count every submitted mip and byte");
    require(stream_stats.heap_allocated_bytes + stream_stats.heap_free_bytes ==
                stream_stats.heap_capacity_bytes,
            "Heap accounting must stay exact across a streaming batch");

    // A draw submitted right after a batch must observe it: the direct queue waits on the copy dep.
    auto target = dev.create_rgba8_texture(width, height, TextureUsage::RenderTarget);
    level_data[0] = make_mip(200U, 0U);
    const TextureMipUpload reupload{0U, level_data[0]};
    const std::uint64_t second_fence = dev.stream_texture_mips(texture, {&reupload, 1U});
    require(second_fence > 0ULL, "The second streaming batch must submit COPY work");
    dev.blit(texture, target);
    require_value(dev.readback(target, 0U), 200U,
                  "A blit after a streaming batch must sample the streamed bytes");

    stream_stats = dev.memory_stats();
    require(stream_stats.streamed_mip_count == 4ULL &&
                stream_stats.streamed_bytes == expected_bytes + level_data[0].size(),
            "Streaming statistics must accumulate across batches");
    require_value(dev.readback(texture, 8U), 24U, "Streaming must not disturb the resident tail");

    require(dev.stream_texture_mips(texture, {}) == 0ULL,
            "An empty streaming batch must not submit COPY work");
    const std::vector<std::byte> tiny(4U, std::byte{0});
    const TextureMipUpload wrong_size{0U, tiny};
    require_throws("A mis-sized streamed mip must be rejected before submission",
                   [&] { (void)dev.stream_texture_mips(texture, {&wrong_size, 1U}); });
    const TextureMipUpload out_of_range{total_mips, level_data[0]};
    require_throws("A streamed mip outside the chain must be rejected",
                   [&] { (void)dev.stream_texture_mips(texture, {&out_of_range, 1U}); });
}

void test_streaming_preflight(Adapter adapter) {
    DeviceOptions opts;
    opts.staging_ring_bytes = 256ULL * 1024ULL;
    opts.heap_chunk_bytes = 2ULL * 1024ULL * 1024ULL;
    Device dev(adapter, opts);

    constexpr std::uint32_t size = 64U;
    constexpr std::uint32_t total_mips = 4U;
    constexpr std::uint32_t head_mips = 2U;
    const auto make_mip = [](std::uint32_t value, std::uint32_t mip) {
        const std::uint32_t extent = std::max(1U, size >> mip);
        std::vector<std::byte> pixels(static_cast<std::size_t>(extent) * extent * 4U);
        for (std::size_t p = 0; p < pixels.size(); p += 4U) {
            pixels[p + 0] = pixels[p + 1] = pixels[p + 2] = static_cast<std::byte>(value);
            pixels[p + 3] = std::byte{255};
        }
        return pixels;
    };

    auto texture = dev.create_streaming_texture2d(size, size, TextureFormat::Rgba8Unorm, head_mips,
                                                 total_mips);
    for (std::uint32_t mip = 0; mip < total_mips; ++mip) {
        dev.upload(texture, make_mip(10U + mip, mip), mip);
    }
    (void)dev.evict_texture_mips(texture);
    const auto before = dev.memory_stats();
    require(!texture.high_mips_resident() && before.mip_promotion_count == 0ULL,
            "The preflight test needs an evicted texture with no promotions yet");

    const auto valid0 = make_mip(70U, 0U);
    const auto valid1 = make_mip(71U, 1U);
    const std::vector<std::byte> tiny(4U, std::byte{0});
    const TextureMipUpload wrong_size{0U, tiny};
    const TextureMipUpload out_of_range{total_mips, valid0};
    const std::array<TextureMipUpload, 2> duplicate{
        {TextureMipUpload{0U, valid0}, TextureMipUpload{0U, valid0}}};
    const std::array<TextureMipUpload, 2> valid_then_invalid{
        {TextureMipUpload{0U, valid0}, TextureMipUpload{total_mips, valid0}}};

    require_throws("A mis-sized streamed mip must be rejected",
                   [&] { (void)dev.stream_texture_mips(texture, {&wrong_size, 1U}); });
    require_throws("A streamed mip outside the chain must be rejected",
                   [&] { (void)dev.stream_texture_mips(texture, {&out_of_range, 1U}); });
    require_throws("A duplicate streamed mip must be rejected",
                   [&] { (void)dev.stream_texture_mips(texture, duplicate); });
    require_throws("A valid mip followed by invalid input must reject the whole batch",
                   [&] { (void)dev.stream_texture_mips(texture, valid_then_invalid); });

    const auto rejected = dev.memory_stats();
    require(!texture.high_mips_resident(), "Rejected streaming must not promote the evicted resource");
    require(rejected.mip_promotion_count == before.mip_promotion_count &&
                rejected.copy_queue_submissions == before.copy_queue_submissions &&
                rejected.streamed_mip_count == before.streamed_mip_count &&
                rejected.streamed_bytes == before.streamed_bytes &&
                rejected.heap_allocated_bytes == before.heap_allocated_bytes,
            "Rejected streaming must produce no promotion, submission, counter or heap change");

    // Tail-only input never needs the high-resolution resource, so it must not promote it.
    const auto tail_pixels = make_mip(33U, total_mips - 1U);
    const TextureMipUpload tail_upload{total_mips - 1U, tail_pixels};
    const auto tail_fence = dev.stream_texture_mips(texture, {&tail_upload, 1U});
    require(tail_fence > 0ULL && !texture.high_mips_resident(),
            "A tail-only streaming batch must not promote the evicted resource");
    dev.wait_copy_fence(tail_fence);
    require(dev.readback(texture, total_mips - 1U) == tail_pixels, "Tail-only contents mismatch");
    const auto tail_stats = dev.memory_stats();
    require(tail_stats.copy_queue_submissions == before.copy_queue_submissions + 1ULL,
            "A tail-only batch must use exactly one COPY submission");
    require(tail_stats.mip_promotion_count == 0ULL, "Tail-only streaming must not promote");

    const std::array<TextureMipUpload, 2> head_batch{
        {TextureMipUpload{0U, valid0}, TextureMipUpload{1U, valid1}}};
    const auto head_fence = dev.stream_texture_mips(texture, head_batch);
    require(texture.high_mips_resident(), "A head batch must promote the evicted resource");
    dev.wait_copy_fence(head_fence);
    const auto head_stats = dev.memory_stats();
    require(head_stats.mip_promotion_count == 1ULL, "The head batch must promote exactly once");
    require(head_stats.copy_queue_submissions == tail_stats.copy_queue_submissions + 1ULL,
            "A two-mip head batch must use one COPY submission");
    require(head_stats.streamed_mip_count == before.streamed_mip_count + 3ULL,
            "Every accepted mip must be counted once");
    require(dev.readback(texture, 0U) == valid0 && dev.readback(texture, 1U) == valid1,
            "Batched head contents mismatch");
}

void test_tail_first_texture_promotion(Adapter adapter) {
    Device dev(adapter);
    const auto before = dev.memory_stats();
    auto texture = dev.create_streaming_texture2d_tail(
        256U, 256U, TextureFormat::Rgba8Unorm, 3U, 9U, D3D12_RESOURCE_STATE_COPY_DEST);
    const auto created = dev.memory_stats();
    require(!texture.high_mips_resident() && texture.active_mip_offset() == 3U,
            "Tail-first allocation must expose the original mip offset");
    require(created.mip_evicted_texture_count == before.mip_evicted_texture_count + 1ULL &&
                created.mip_promotion_count == before.mip_promotion_count &&
                created.mip_reclaimed_bytes == before.mip_reclaimed_bytes,
            "Tail-first creation must register an absent head without recording reclamation");

    const std::vector<std::byte> tail(32U * 32U * 4U, std::byte{0x5a});
    dev.upload(texture, tail, 3U);
    require(dev.readback(texture, 3U) == tail && !texture.high_mips_resident(),
            "Tail mip must survive an upload and readback without head promotion");

    const std::vector<std::byte> head(256U * 256U * 4U, std::byte{0x37});
    const TextureMipUpload upload{0U, head};
    dev.wait_copy_fence(dev.stream_texture_mips(texture, {&upload, 1U}));
    const auto promoted = dev.memory_stats();
    require(texture.high_mips_resident() && texture.active_mip_offset() == 0U &&
                promoted.mip_promotion_count == before.mip_promotion_count + 1ULL &&
                promoted.mip_evicted_texture_count == before.mip_evicted_texture_count,
            "Streaming the first mip must promote the absent head exactly once");
    require(dev.readback(texture, 0U) == head && dev.readback(texture, 3U) == tail,
            "Promoted head and original tail must both produce byte-exact readbacks");
}

void test_small_placed_bc_tails(Adapter adapter) {
    Device dev(adapter);
    const auto standalone_small = dev.create_texture2d(128U, 128U, TextureFormat::Bc7Unorm,
                                                       TextureUsage::Sampled, 6U);
    const auto before = dev.memory_stats();
    auto first = dev.create_streaming_texture2d_tail(512U, 512U, TextureFormat::Bc7Unorm, 2U, 8U);
    auto second = dev.create_streaming_texture2d_tail(512U, 512U, TextureFormat::Bc7Unorm, 2U, 8U);
    auto bc1_tail = dev.create_streaming_texture2d_tail(512U, 512U, TextureFormat::Bc1Unorm, 2U, 8U);
    const auto after = dev.memory_stats();
    const auto first_bytes = first.total_resident_bytes();
    const auto second_bytes = second.total_resident_bytes();
    const auto bc1_bytes = bc1_tail.total_resident_bytes();
    constexpr std::uint64_t default_placement = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
    require(first_bytes == second_bytes &&
                first_bytes <= default_placement &&
                standalone_small.total_resident_bytes() == first_bytes &&
                bc1_bytes <= first_bytes &&
                after.heap_allocated_bytes == before.heap_allocated_bytes + first_bytes + second_bytes + bc1_bytes,
            "Small BC tails and standalone small textures must account for their actual placed allocation sizes");
    const auto alignment = first.active_native_resource()->GetDesc().Alignment;
    if (first_bytes < default_placement) {
        require(alignment == D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT,
                "Tight placement must use the resource alignment accepted by D3D12");
    }
    const std::vector<std::byte> first_blocks(32U * 32U * 16U, std::byte{0x15});
    const std::vector<std::byte> second_blocks(32U * 32U * 16U, std::byte{0x47});
    const std::vector<std::byte> bc1_blocks(32U * 32U * 8U, std::byte{0x2b});
    dev.upload(first, first_blocks, 2U);
    dev.upload(second, second_blocks, 2U);
    dev.upload(bc1_tail, bc1_blocks, 2U);
    require(dev.readback(first, 2U) == first_blocks &&
                dev.readback(second, 2U) == second_blocks &&
                dev.readback(bc1_tail, 2U) == bc1_blocks,
            "Packed BC tails must each preserve their own blocks");
    const std::vector<std::byte> head_blocks(128U * 128U * 16U, std::byte{0x6c});
    const TextureMipUpload high_mip{0U, head_blocks};
    dev.wait_copy_fence(dev.stream_texture_mips(first, {&high_mip, 1U}));
    require(first.high_mips_resident() && !second.high_mips_resident() &&
                dev.readback(first, 0U) == head_blocks &&
                dev.readback(first, 2U) == first_blocks &&
                dev.readback(second, 2U) == second_blocks &&
                dev.readback(bc1_tail, 2U) == bc1_blocks,
            "Promoting one packed tail must preserve its tail and its neighbors");
    std::cout << "BC7 mip tail: " << first_bytes << " placed bytes (BC1 tail " << bc1_bytes
              << ", default " << default_placement << ")\n";
}

void test_descriptor_pool_paging(Adapter adapter) {
    DeviceOptions opts;
    opts.staging_ring_bytes = 1024ULL * 1024ULL;
    opts.heap_chunk_bytes = 4ULL * 1024ULL * 1024ULL;
    Device dev(adapter, opts);

    constexpr std::uint32_t count = 300U;
    auto target = dev.create_rgba8_texture(8U, 8U, TextureUsage::RenderTarget);
    std::vector<std::byte> pixel(8U * 8U * 4U, std::byte{0x20});
    for (std::size_t p = 0; p < pixel.size(); p += 4U) {
        pixel[p + 3] = std::byte{255};
    }

    std::vector<Device::Texture2D> textures;
    textures.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        textures.push_back(
            dev.create_texture2d(8U, 8U, TextureFormat::Rgba8Unorm, TextureUsage::Sampled, 1U));
        dev.upload(textures.back(), pixel);
        dev.blit(textures.back(), target);
    }
    auto stats = dev.memory_stats();
    require(stats.descriptor_pool_live == count,
            "Every live sampled texture must hold exactly one descriptor");
    require(stats.descriptor_pool_pages >= 2U,
            "More live descriptors than a page must create additional pages");
    require(stats.descriptor_pool_capacity >= count,
            "Reported capacity must cover the live descriptors");
    require(stats.descriptor_pool_peak >= count, "Peak must reach the live descriptor count");

    textures.erase(textures.begin(), textures.begin() + count / 2U);
    dev.wait_idle();
    const auto pages_after_release = dev.memory_stats().descriptor_pool_pages;
    for (std::uint32_t i = 0; i < count / 2U; ++i) {
        textures.push_back(
            dev.create_texture2d(8U, 8U, TextureFormat::Rgba8Unorm, TextureUsage::Sampled, 1U));
        dev.upload(textures.back(), pixel);
        dev.blit(textures.back(), target);
    }
    stats = dev.memory_stats();
    require(stats.descriptor_pool_live == count,
            "The refilled pool must hold exactly the live descriptors");
    require(stats.descriptor_pool_pages == pages_after_release,
            "Recycling released descriptor pages must not create more pages");
    require(stats.descriptor_pool_reuses > 0ULL, "Released descriptor slots must be reused");
    require(dev.readback(target, 0U) == pixel, "Paged descriptor draws must still render correctly");
}

void test_review_regressions(Adapter adapter) {
    DeviceOptions opts;
    opts.staging_ring_bytes = 512;
    opts.heap_chunk_bytes = 1024ULL * 1024ULL;
    Device dev(adapter, opts);
    auto source = dev.create_rgba8_texture(8, 8, TextureUsage::Sampled);
    auto streamed = dev.create_streaming_texture2d(8, 8, TextureFormat::Rgba8Unorm, 1, 4);
    auto output = dev.create_rgba8_texture(8, 8, TextureUsage::RenderTarget);
    const std::vector<std::byte> pixels(8 * 8 * 4, std::byte{0xa7});
    dev.upload(source, pixels);
    const auto before_bounds = dev.memory_stats();
    const auto direct_before_bounds = dev.current_fence();
    const auto expect_bounds = [](const auto& operation) {
        try {
            operation();
        } catch (const std::out_of_range&) {
            return;
        }
        throw std::runtime_error("Invalid texture mip must report std::out_of_range");
    };
    expect_bounds([&] { (void)dev.readback(streamed, 4); });
    expect_bounds([&] { dev.copy_texture_region(streamed, {0, 0, 8, 8}, output, 0, 0, 4, 0); });
    expect_bounds([&] { dev.copy_texture_region(source, {0, 0, 8, 8}, streamed, 0, 0, 0, 4); });
    expect_bounds([&] { dev.copy_reinterpret(streamed, output, 4, 0); });
    expect_bounds([&] { dev.copy_reinterpret(source, streamed, 0, 4); });
    require(dev.current_fence() == direct_before_bounds &&
                dev.memory_stats().copy_queue_submissions == before_bounds.copy_queue_submissions,
            "An out-of-range mip submitted GPU work");
    require_throws("A chain with no initialized fallback was sampled", [&] { dev.blit(streamed, output); });
    dev.copy_texture_region(source, {0, 0, 4, 4}, streamed, 0, 0);
    require_throws("A partial copy made an uninitialized mip sampleable", [&] { dev.blit(streamed, output); });
    require_throws("A partial copy exposed uninitialized bytes to full-mip readback",
                   [&] { (void)dev.readback(streamed, 0); });
    dev.copy_texture_region(source, {0, 0, 8, 8}, streamed, 0, 0);
    dev.blit(streamed, output);
    require(dev.readback(output) == pixels, "Full GPU copy did not make a streaming mip sampleable");
    dev.copy_texture_region(source, {0, 0, 4, 4}, streamed, 0, 0);
    dev.blit(streamed, output);
    require(dev.readback(output) == pixels, "Partial copy invalidated a previously initialized mip");

    (void)dev.evict_texture_mips(streamed);
    dev.set_texture_pinned(streamed, true);
    (void)dev.promote_texture_mips(streamed);
    (void)dev.trim_vram_to_budget(1);
    require(streamed.high_mips_resident(), "Promotion lost the pin set while the head was absent");
    dev.set_texture_pinned(streamed, false);
    (void)dev.trim_vram_to_budget(1);
    require(!streamed.high_mips_resident(), "Unpinned promoted head remained protected from trim");

    const auto before = dev.memory_stats();
    const auto buffer = dev.create_buffer(512);
    detail::copy_test_failure = detail::CopyTestFailure::BeforeExecute;
    require_throws("Pre-execute copy failure was not returned", [&] { dev.enqueue_upload(buffer, 0, pixels); });
    const auto failed = dev.memory_stats();
    require(failed.staging_ring_used_bytes == before.staging_ring_used_bytes &&
                failed.copy_queue_submissions == before.copy_queue_submissions,
            "Failed copy left a staging reservation or counted an unsubmitted fence");
    dev.enqueue_upload(buffer, 0, pixels);
    require(dev.readback(buffer, 0, pixels.size()) == pixels, "Copy retry did not recover the staging ring");

    // An upload larger than the ring uses a dedicated staging object. The real
    // execute succeeds, then the injected signal failure leaves it in flight.
    Device doomed(adapter, opts);
    const std::vector<std::byte> large(1024, std::byte{0x3c});
    {
        auto target = doomed.create_buffer(large.size());
        detail::copy_test_failure = detail::CopyTestFailure::Signal;
        require_throws("Signal failure was not returned", [&] { doomed.enqueue_upload(target, 0, large); });
        require_throws("Poisoned copy queue accepted work", [&] { doomed.enqueue_upload(target, 0, large); });
    }
    require(doomed.memory_stats().heap_allocated_bytes != 0, "An unfenced copy released the target allocation");
}

void test_budget_driven_mip_eviction(Adapter adapter) {
    DeviceOptions opts;
    opts.staging_ring_bytes = 256ULL * 1024ULL;
    opts.heap_chunk_bytes = 1ULL * 1024ULL * 1024ULL;
    opts.enable_heap_suballocation = true;
    Device dev(adapter, opts);

    constexpr std::uint32_t width = 256U;
    constexpr std::uint32_t height = 256U;
    constexpr std::uint32_t total_mips = 9U;
    constexpr std::uint32_t head_mips = 3U;
    const auto make_mip = [](std::uint32_t value, std::uint32_t mip) {
        const std::uint32_t mip_width = std::max(1U, 256U >> mip);
        const std::uint32_t mip_height = std::max(1U, 256U >> mip);
        std::vector<std::byte> pixels(static_cast<std::size_t>(mip_width) * mip_height * 4U);
        for (std::size_t p = 0; p < pixels.size(); p += 4U) {
            pixels[p + 0] = static_cast<std::byte>(value);
            pixels[p + 1] = static_cast<std::byte>(value);
            pixels[p + 2] = static_cast<std::byte>(value);
            pixels[p + 3] = static_cast<std::byte>(255U);
        }
        return pixels;
    };

    // Three streaming textures, oldest-first so the LRU order is deterministic.
    std::vector<Device::Texture2D> textures;
    for (std::uint32_t i = 0; i < 3U; ++i) {
        textures.push_back(dev.create_streaming_texture2d(width, height, TextureFormat::Rgba8Unorm,
                                                         head_mips, total_mips));
        // Upload the head mips and the first tail mip: after eviction the clamped blit samples it.
        for (std::uint32_t mip = 0; mip <= head_mips; ++mip) {
            dev.upload(textures.back(), make_mip(100U + i, mip), mip);
        }
        dev.advance_frame();
    }
    dev.set_texture_pinned(textures[1], true);
    dev.touch_resource(textures[2]);

    const auto before = dev.memory_stats();
    const std::uint64_t cold_head_bytes = textures[0].high_mip_bytes();
    require(before.mip_streaming_texture_count == 3U && cold_head_bytes > 0ULL,
            "Budget eviction test needs three live streaming textures");

    // A budget whose 85% high-water mark sits just under current live usage: the coldest
    // high-resolution resource alone must come back, and the pinned one must not.
    dev.set_vram_budget_override(before.heap_allocated_bytes + before.staging_ring_capacity_bytes);
    const std::size_t evicted = dev.trim_vram_to_budget(0ULL);
    require(evicted >= 1U, "A tight budget must release at least one high-resolution resource");

    const auto after = dev.memory_stats();
    require(after.mip_evicted_texture_count == 1U,
            "Exactly the coldest streaming texture must be demoted to its tail");
    require(!textures[0].high_mips_resident(), "The oldest streaming texture must be evicted first");
    require(textures[1].high_mips_resident(), "A pinned streaming texture must survive the budget trim");
    require(textures[2].high_mips_resident(), "A recently used streaming texture must survive the trim");
    require(after.mip_reclaimed_bytes == cold_head_bytes,
            "Budget eviction must count the bytes it released");
    require(after.heap_allocated_bytes + cold_head_bytes == before.heap_allocated_bytes,
            "Budget eviction must return the high-resolution block to the allocator");
    require(after.heap_allocated_bytes + after.heap_free_bytes == after.heap_capacity_bytes,
            "Heap accounting must stay exact across a budget-driven mip eviction");

    // The evicted texture still samples from its tail, and the pinned one is untouched.
    auto tail_target = dev.create_rgba8_texture(32U, 32U, TextureUsage::RenderTarget);
    auto full_target = dev.create_rgba8_texture(width, height, TextureUsage::RenderTarget);
    BlitOptions clamped;
    clamped.source_mip = 0U;
    dev.blit(textures[0], tail_target, clamped);  // clamps to mip 3, the first resident mip
    const auto clamped_pixels = dev.readback(tail_target, 0U);
    require(!clamped_pixels.empty() && clamped_pixels[0] == std::byte{100} &&
                clamped_pixels[3] == std::byte{255},
            "An evicted streaming texture must still sample its resident tail mip");
    dev.blit(textures[1], full_target, clamped);
    const auto pinned_pixels = dev.readback(full_target, 0U);
    require(!pinned_pixels.empty() && pinned_pixels[0] == std::byte{101},
            "A pinned streaming texture under budget pressure must keep its high-resolution mips");

    // The demoted texture comes back through promotion plus streaming, the way a streamer restores it.
    (void)dev.promote_texture_mips(textures[0]);
    const auto streamed = make_mip(7U, 0U);
    const TextureMipUpload upload{0U, streamed};
    require(dev.stream_texture_mips(textures[0], {&upload, 1U}) > 0ULL,
            "A promoted texture must accept a streaming batch");
    dev.blit(textures[0], full_target, clamped);
    const auto restored = dev.readback(full_target, 0U);
    require(!restored.empty() && restored[0] == std::byte{7} && restored[3] == std::byte{255},
            "A re-streamed texture must sample its new high-resolution mip");
    dev.set_vram_budget_override(0ULL);
}

// Bounded soak: repeats the streaming lifecycle end to end and checks the accounting identity every
// cycle, so a leak, a stale proof or a lost tail shows up as a failure rather than a slow drift.
void stress_soak(Adapter adapter, double seconds) {
    DeviceOptions opts;
    opts.staging_ring_bytes = 256ULL * 1024ULL;
    opts.heap_chunk_bytes = 2ULL * 1024ULL * 1024ULL;
    opts.enable_heap_suballocation = true;
    Device dev(adapter, opts);

    const auto fill = [](std::uint32_t value, std::uint32_t mip) {
        const std::uint32_t w = std::max(1U, 256U >> mip);
        const std::uint32_t h = std::max(1U, 256U >> mip);
        std::vector<std::byte> pixels(static_cast<std::size_t>(w) * h * 4U);
        for (std::size_t p = 0; p < pixels.size(); p += 4U) {
            pixels[p + 0] = static_cast<std::byte>(value);
            pixels[p + 1] = static_cast<std::byte>(value);
            pixels[p + 2] = static_cast<std::byte>(value);
            pixels[p + 3] = static_cast<std::byte>(255U);
        }
        return pixels;
    };

    auto full_target = dev.create_texture2d(256U, 256U, TextureFormat::Rgba8Unorm,
                                            TextureUsage::RenderTarget, 1U);
    auto tail_target = dev.create_texture2d(32U, 32U, TextureFormat::Rgba8Unorm,
                                            TextureUsage::RenderTarget, 1U);
    const auto start = std::chrono::steady_clock::now();
    std::uint64_t iterations = 0;
    std::uint32_t counter = 1U;
    BlitOptions options;
    options.source_mip = 0U;
    while (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < seconds) {
        const auto base = counter & 0xFFU;
        auto texture = dev.create_streaming_texture2d(256U, 256U, TextureFormat::Rgba8Unorm, 3U, 9U);
        for (std::uint32_t mip = 0U; mip <= 3U; ++mip) {
            dev.enqueue_upload(texture, fill((base + mip) & 0xFFU, mip), mip);
        }
        dev.blit(texture, full_target, options);
        auto pixels = dev.readback(full_target, 0U);
        require(!pixels.empty() && pixels[0] == static_cast<std::byte>(base),
                "Soak: staged upload before eviction did not reach the target");

        require(dev.evict_texture_mips(texture) > 0ULL, "Soak: eviction reclaimed nothing");
        dev.blit(texture, tail_target, options);  // clamps to mip 3, the first resident mip
        pixels = dev.readback(tail_target, 0U);
        require(!pixels.empty() && pixels[0] == static_cast<std::byte>((base + 3U) & 0xFFU),
                "Soak: clamped sampling did not read the resident tail");

        (void)dev.promote_texture_mips(texture);
        std::vector<std::vector<std::byte>> payloads;
        std::vector<TextureMipUpload> uploads;
        for (std::uint32_t mip = 0U; mip < 3U; ++mip) {
            payloads.push_back(fill((base + 40U + mip) & 0xFFU, mip));
            uploads.push_back(TextureMipUpload{mip, payloads.back()});
        }
        require(dev.stream_texture_mips(texture, uploads) > 0ULL,
                "Soak: streaming batch submitted no work");
        dev.blit(texture, full_target, options);
        pixels = dev.readback(full_target, 0U);
        require(!pixels.empty() && pixels[0] == static_cast<std::byte>((base + 40U) & 0xFFU),
                "Soak: streamed promotion did not reach the target");

        const auto stats = dev.memory_stats();
        require(stats.heap_allocated_bytes + stats.heap_free_bytes == stats.heap_capacity_bytes,
                "Soak: heap accounting drifted");
        require(stats.mip_streaming_texture_count >= 1U && stats.mip_reclaimed_bytes > 0ULL,
                "Soak: streaming statistics did not track the cycle");

        ++iterations;
        counter += 32U;
        if ((iterations % 8U) == 0U) {
            (void)dev.reclaim_empty_heap_chunks();
            dev.advance_frame();
        }
    }
    dev.wait_idle();
    const auto final_stats = dev.memory_stats();
    require(final_stats.heap_allocated_bytes + final_stats.heap_free_bytes ==
                final_stats.heap_capacity_bytes,
            "Soak: heap accounting drifted at shutdown");
    std::cout << "rhi_memory_manager_test soak: " << iterations << " streaming cycles in " << seconds
              << " s on " << (adapter == Adapter::Hardware ? "hardware" : "warp")
              << " (reclaimed " << final_stats.mip_reclaimed_bytes << " bytes, promoted "
              << final_stats.mip_promotion_count << " head resources)\n";
}

void test_performance_monitoring(Adapter adapter) {
    DeviceOptions opts;
    opts.staging_ring_bytes = 256ULL * 1024ULL;
    Device dev(adapter, opts);

    // The first snapshot only establishes a baseline.
    const auto baseline = dev.performance_snapshot();
    require(baseline.copy_submissions_since_previous == 0ULL &&
                baseline.uploaded_bytes_since_previous == 0ULL &&
                baseline.frames_since_previous == 0ULL,
            "The first performance snapshot must report zero deltas");

    auto texture = dev.create_texture2d(128U, 128U, TextureFormat::Rgba8Unorm);
    const std::vector<std::byte> pixels(static_cast<std::size_t>(128U) * 128U * 4U, std::byte{9});
    dev.upload(texture, pixels);
    auto target = dev.create_rgba8_texture(128U, 128U, TextureUsage::RenderTarget);
    dev.blit(texture, target);
    (void)dev.readback(target, 0U);

    const auto first = dev.performance_snapshot();
    require(first.copy_submissions_since_previous >= 1ULL,
            "The staged upload must show up as a COPY submission");
    require(first.uploaded_bytes_since_previous >= pixels.size(),
            "Uploaded bytes must count the payload and its staging padding");
    require(first.frames_since_previous == 0ULL && first.frames_per_second == 0.0,
            "No frame advance means no frame rate");

    dev.advance_frame();
    dev.advance_frame();
    const auto second = dev.performance_snapshot();
    require(second.frames_since_previous == 2ULL,
            "Frame deltas must follow advance_frame");
    require(second.elapsed_seconds_since_previous > 0.0 && second.frames_per_second > 0.0,
            "A frame interval must produce an elapsed time and a frame rate");
    require(second.copy_submissions_since_previous == 0ULL,
            "The second snapshot must only report the interval's own work");

    dev.reset_performance_baseline();
    const auto cleared = dev.performance_snapshot();
    require(cleared.frames_since_previous == 0ULL && cleared.copy_submissions_since_previous == 0ULL &&
                cleared.uploaded_bytes_since_previous == 0ULL,
            "Resetting the baseline must clear every delta");

    dev.upload(texture, pixels);
    const auto after_reset = dev.performance_snapshot();
    require(after_reset.copy_submissions_since_previous >= 1ULL &&
                after_reset.uploaded_bytes_since_previous >= pixels.size(),
            "Monitoring must keep counting after a baseline reset");
    require(after_reset.heap_allocated_bytes >= static_cast<std::uint64_t>(pixels.size()),
            "Snapshots must carry the current heap allocation figure");
    const auto footprint = dev.memory_stats();
    require(footprint.process_private_bytes > 0ULL && footprint.process_working_set_bytes > 0ULL,
            "MemoryStats must report the process footprint for the memory baseline");
}

void test_descriptor_pool_rebinding(Adapter adapter) {
    DeviceOptions opts;
    opts.staging_ring_bytes = 256ULL * 1024ULL;
    opts.heap_chunk_bytes = 2ULL * 1024ULL * 1024ULL;
    Device dev(adapter, opts);

    constexpr std::uint32_t size = 64U;
    const auto solid = [](std::uint32_t value, std::uint32_t mip = 0U) {
        const std::uint32_t extent = std::max(1U, size >> mip);
        std::vector<std::byte> pixels(static_cast<std::size_t>(extent) * extent * 4U);
        for (std::size_t p = 0; p < pixels.size(); p += 4U) {
            pixels[p + 0] = static_cast<std::byte>(value);
            pixels[p + 1] = static_cast<std::byte>(value);
            pixels[p + 2] = static_cast<std::byte>(value);
            pixels[p + 3] = std::byte{255};
        }
        return pixels;
    };
    const auto require_uniform = [](const std::vector<std::byte>& pixels, std::uint32_t value,
                                    const char* msg) {
        const auto expected = static_cast<std::byte>(value);
        require(!pixels.empty() && pixels.size() % 4U == 0U, msg);
        for (std::size_t p = 0; p < pixels.size(); p += 4U) {
            if (pixels[p] != expected || pixels[p + 1] != expected || pixels[p + 2] != expected ||
                pixels[p + 3] != std::byte{255}) {
                throw std::runtime_error(msg);
            }
        }
    };

    const auto provisioned = dev.memory_stats();
    require(provisioned.descriptor_pool_capacity >= 64U && provisioned.descriptor_pool_live == 0U,
            "A fresh device must own a provisioned but empty descriptor pool");

    {
        auto first = dev.create_texture2d(size, size, TextureFormat::Rgba8Unorm,
                                          TextureUsage::Sampled, 1U);
        auto second = dev.create_texture2d(size, size, TextureFormat::Rgba8Unorm,
                                           TextureUsage::Sampled, 1U);
        auto target = dev.create_rgba8_texture(size, size, TextureUsage::RenderTarget);
        // Mip 2 (the evicted texture's tail base) is 16x16, and a blit requires equal extents.
        auto tail_target = dev.create_rgba8_texture(size / 4U, size / 4U, TextureUsage::RenderTarget);
        dev.upload(first, solid(7U));
        dev.upload(second, solid(9U));

        dev.blit(first, target);
        require_uniform(dev.readback(target, 0U), 7U, "First pooled descriptor blit mismatch");
        auto stats = dev.memory_stats();
        require(stats.descriptor_pool_live == 1U && stats.descriptor_updates == 1U &&
                    stats.descriptor_reuses == 0U,
                "The first blit must allocate one descriptor and write it exactly once");

        for (std::uint32_t i = 0; i < 8U; ++i) {
            dev.blit(first, target);
        }
        stats = dev.memory_stats();
        require(stats.descriptor_pool_live == 1U && stats.descriptor_updates == 1U &&
                    stats.descriptor_reuses == 8U,
                "An unchanged texture binding must reuse its descriptor without rewriting it");

        dev.blit(second, target);
        require_uniform(dev.readback(target, 0U), 9U, "Second pooled descriptor blit mismatch");
        stats = dev.memory_stats();
        require(stats.descriptor_pool_live == 2U && stats.descriptor_updates == 2U,
                "A different texture must allocate and write its own descriptor");

        // Create -> evict -> promote -> stream, all sampled through the same pooled descriptor.
        auto streamed = dev.create_streaming_texture2d(size, size, TextureFormat::Rgba8Unorm, 2U, 4U);
        for (std::uint32_t mip = 0; mip < 4U; ++mip) {
            dev.upload(streamed, solid(20U + mip, mip), mip);
        }
        dev.blit(streamed, target);
        require_uniform(dev.readback(target, 0U), 20U,
                        "A streaming texture must sample mip 0 through a pooled descriptor");
        stats = dev.memory_stats();
        require(stats.descriptor_pool_live == 3U && stats.descriptor_updates == 3U,
                "The streaming texture must get a third pooled descriptor");

        // Eviction frees the resource behind mip 0: the draw must rebind the descriptor to the
        // resident tail, reusing the same slot but rewriting it rather than leaving it stale.
        (void)dev.evict_texture_mips(streamed);
        dev.blit(streamed, tail_target);
        require_uniform(dev.readback(tail_target, 0U), 22U,
                        "An evicted texture must rebind its descriptor to the resident tail mip");
        stats = dev.memory_stats();
        require(stats.descriptor_pool_live == 3U,
                "Rebinding after eviction must reuse the texture descriptor, not allocate another");
        require(stats.descriptor_updates == 4U,
                "Rebinding after eviction must rewrite the descriptor for the new resource");

        const std::uint64_t updates_after_eviction = stats.descriptor_updates;
        dev.blit(streamed, tail_target);
        require(dev.memory_stats().descriptor_updates == updates_after_eviction,
                "Sampling the resident tail twice must not rewrite an unchanged binding");

        (void)dev.promote_texture_mips(streamed);
        dev.upload(streamed, solid(40U), 0U);
        dev.blit(streamed, target);
        require_uniform(dev.readback(target, 0U), 40U,
                        "A promoted texture must rebind to the new high-resolution resource");
        stats = dev.memory_stats();
        require(stats.descriptor_updates == updates_after_eviction + 1U,
                "Promotion must rewrite the descriptor once for the new resource");
        require(stats.descriptor_pool_live == 3U,
                "Promotion must not leak or duplicate the texture descriptor");

        // Streaming replaces mip contents inside the same resource, so the descriptor is reused
        // and the new pixels are sampled without a rewrite.
        const auto streamed_pixels = solid(60U);
        const std::array<TextureMipUpload, 1> streamed_upload{{{0U, streamed_pixels}}};
        dev.wait_copy_fence(dev.stream_texture_mips(streamed, streamed_upload));
        const std::uint64_t updates_before_stream = stats.descriptor_updates;
        dev.blit(streamed, target);
        require_uniform(dev.readback(target, 0U), 60U,
                        "A streamed mip must sample the new contents through the cached descriptor");
        require(dev.memory_stats().descriptor_updates == updates_before_stream,
                "Streaming new mip contents must not invalidate an unchanged descriptor binding");
    }

    // Destroying every texture must return its descriptor to the pool so the memory is reusable.
    const auto final_stats = dev.memory_stats();
    require(final_stats.descriptor_pool_live == 0U,
            "Destroying every texture must return all pooled descriptors");
    require(final_stats.descriptor_releases >= 3U,
            "Every texture descriptor must be released exactly once");
    require(final_stats.descriptor_pool_peak == 3U,
            "Peak descriptor use must match the number of distinct sampled textures");
}

void benchmark_mip_eviction_stall(Adapter adapter) {
    DeviceOptions opts;
    opts.staging_ring_bytes = 32ULL * 1024ULL * 1024ULL;
    opts.heap_chunk_bytes = 8ULL * 1024ULL * 1024ULL;
    opts.enable_heap_suballocation = true;
    Device dev(adapter, opts);

    constexpr std::uint32_t heavy_dim = 2048U;
    constexpr std::uint32_t tex_dim = 256U;
    constexpr std::uint32_t head_mips = 3U;
    constexpr std::uint32_t total_mips = 9U;

    const auto make_pixels = [](std::uint32_t dim, std::uint8_t value) {
        std::vector<std::byte> pixels(static_cast<std::size_t>(dim) * dim * 4U,
                                      static_cast<std::byte>(value));
        for (std::size_t i = 3U; i < pixels.size(); i += 4U) {
            pixels[i] = std::byte{255};
        }
        return pixels;
    };

    auto heavy_src = dev.create_rgba8_texture(heavy_dim, heavy_dim, TextureUsage::Sampled);
    auto heavy_dst = dev.create_rgba8_texture(heavy_dim, heavy_dim, TextureUsage::RenderTarget);
    dev.upload(heavy_src, make_pixels(heavy_dim, 0x33U));

    auto copy_buf = dev.create_buffer(8ULL * 1024ULL * 1024ULL);
    const std::vector<std::byte> copy_payload(copy_buf.size(), std::byte{0x55});

    auto streamed = dev.create_streaming_texture2d(tex_dim, tex_dim, TextureFormat::Rgba8Unorm,
                                                   head_mips, total_mips);
    const auto head_mip0 = make_pixels(tex_dim, 0xA1U);
    const auto tail_mip = make_pixels(tex_dim >> head_mips, 0x42U);
    dev.upload(streamed, head_mip0, 0U);
    dev.upload(streamed, tail_mip, head_mips);
    auto sample_rt = dev.create_rgba8_texture(tex_dim, tex_dim, TextureUsage::RenderTarget);
    dev.blit(streamed, sample_rt);
    dev.wait_idle();

    constexpr int warmup_rounds = 2;
    constexpr int measured_rounds = 12;
    std::vector<double> samples_ms;
    samples_ms.reserve(measured_rounds);
    std::uint64_t full_drains = 0ULL;
    std::uint64_t total_reclaimed = 0ULL;

    for (int round = 0; round < warmup_rounds + measured_rounds; ++round) {
        if (!streamed.high_mips_resident()) {
            (void)dev.promote_texture_mips(streamed);
            dev.upload(streamed, head_mip0, 0U);
            dev.wait_idle();
        }
        (void)dev.enqueue_upload(copy_buf, 0U, copy_payload);
        dev.blit(heavy_src, heavy_dst);
        dev.blit(heavy_src, heavy_dst);

        const std::uint64_t submitted = dev.current_fence();
        const std::uint64_t before_done = dev.completed_fence();
        const auto t0 = std::chrono::steady_clock::now();
        const std::uint64_t reclaimed = dev.evict_texture_mips(streamed);
        const auto t1 = std::chrono::steady_clock::now();
        const std::uint64_t after_done = dev.completed_fence();

        require(reclaimed > 0ULL && !streamed.high_mips_resident(),
                "Benchmark eviction must demote the streaming head");
        dev.wait_idle();

        if (round >= warmup_rounds) {
            const double elapsed_ms =
                std::chrono::duration<double, std::milli>(t1 - t0).count();
            samples_ms.push_back(elapsed_ms);
            total_reclaimed += reclaimed;
            if (submitted > before_done && after_done >= submitted) {
                ++full_drains;
            }
        }
    }

    std::vector<double> sorted = samples_ms;
    std::sort(sorted.begin(), sorted.end());
    const double sum_ms = std::accumulate(samples_ms.begin(), samples_ms.end(), 0.0);
    const double avg_ms = sum_ms / static_cast<double>(samples_ms.size());
    const auto pct = [&](double q) {
        const std::size_t idx =
            std::min(sorted.size() - 1U, static_cast<std::size_t>(q * static_cast<double>(sorted.size() - 1U)));
        return sorted[idx];
    };

    const auto s = dev.memory_stats();
    const auto& info = dev.adapter_info();
    std::cout << std::fixed << std::setprecision(4)
              << "{\"bench\":\"mip_eviction_unrelated_work\""
              << ",\"vendor\":" << info.vendor_id << ",\"device\":" << info.device_id
              << ",\"rounds\":" << measured_rounds
              << ",\"full_queue_drains\":" << full_drains
              << ",\"evict_min_ms\":" << sorted.front()
              << ",\"evict_p50_ms\":" << pct(0.50)
              << ",\"evict_p95_ms\":" << pct(0.95)
              << ",\"evict_max_ms\":" << sorted.back()
              << ",\"evict_avg_ms\":" << avg_ms
              << ",\"total_reclaimed_bytes\":" << total_reclaimed
              << ",\"local_budget_bytes\":" << s.local_budget_bytes
              << ",\"local_usage_bytes\":" << s.local_usage_bytes
              << ",\"nonlocal_budget_bytes\":" << s.nonlocal_budget_bytes
              << ",\"nonlocal_usage_bytes\":" << s.nonlocal_usage_bytes
              << ",\"process_private_bytes\":" << s.process_private_bytes
              << ",\"process_working_set_bytes\":" << s.process_working_set_bytes
              << ",\"heap_capacity_bytes\":" << s.heap_capacity_bytes
              << ",\"heap_allocated_bytes\":" << s.heap_allocated_bytes
              << ",\"heap_free_bytes\":" << s.heap_free_bytes
              << ",\"staging_ring_capacity_bytes\":" << s.staging_ring_capacity_bytes
              << ",\"descriptor_pool_live\":" << s.descriptor_pool_live
              << ",\"descriptor_pool_pages\":" << s.descriptor_pool_pages << "}\n";
}

}  // namespace

int main(int argc, char** argv) {
    Adapter adapter = Adapter::Warp;
    bool validate = false;
    bool allocator_only = false;
    bool stats_only = false;
    bool bench_eviction = false;
    double soak_seconds = 0.0;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--hardware") {
            adapter = Adapter::Hardware;
        } else if (arg == "--warp") {
            adapter = Adapter::Warp;
        } else if (arg == "--validate") {
            validate = true;
        } else if (arg == "--soak" && i + 1 < argc) {
            soak_seconds = std::stod(argv[++i]);
            if (!(soak_seconds > 0.0) || soak_seconds > 3600.0) {
                std::cerr << "--soak takes seconds in (0, 3600]\n";
                return 2;
            }
        } else if (arg == "--stats") {
            // One-shot footprint report (M17 baseline); no test work is run.
            stats_only = true;
        } else if (arg == "--bench-eviction") {
            bench_eviction = true;
        } else if (arg == "--allocator-only") {
            // Portable allocator coverage (size classes, quiescence matrix, hardening): no device.
            allocator_only = true;
        } else {
            std::cerr << "Unknown option: " << arg << '\n';
            return 2;
        }
    }
    try {
        if (validate) {
            Device::enable_gpu_validation();
        }
        if (bench_eviction) {
            benchmark_mip_eviction_stall(adapter);
            return 0;
        }
        if (stats_only) {
            Device report(adapter);
            auto source = report.create_texture2d(64U, 64U, TextureFormat::Rgba8Unorm,
                                                  TextureUsage::Sampled, 1U);
            auto destination = report.create_rgba8_texture(64U, 64U, TextureUsage::RenderTarget);
            std::vector<std::byte> pixels(64U * 64U * 4U, std::byte{0x40});
            report.upload(source, pixels);
            report.blit(source, destination);
            (void)report.readback(destination);
            const auto s = report.memory_stats();
            const auto& info = report.adapter_info();
            std::cout << "{\"vendor\":" << info.vendor_id << ",\"device\":" << info.device_id
                      << ",\"subsystem\":" << info.subsystem_id << ",\"luid\":" << info.luid
                      << ",\"dedicated_video_memory\":" << info.dedicated_video_memory
                      << ",\"local_budget_bytes\":" << s.local_budget_bytes
                      << ",\"local_usage_bytes\":" << s.local_usage_bytes
                      << ",\"nonlocal_budget_bytes\":" << s.nonlocal_budget_bytes
                      << ",\"nonlocal_usage_bytes\":" << s.nonlocal_usage_bytes
                      << ",\"process_private_bytes\":" << s.process_private_bytes
                      << ",\"process_working_set_bytes\":" << s.process_working_set_bytes
                      << ",\"heap_capacity_bytes\":" << s.heap_capacity_bytes
                      << ",\"heap_allocated_bytes\":" << s.heap_allocated_bytes
                      << ",\"heap_free_bytes\":" << s.heap_free_bytes
                      << ",\"heap_largest_free_block_bytes\":" << s.heap_largest_free_block_bytes
                      << ",\"heap_size_classes\":" << s.heap_size_classes.size()
                      << ",\"staging_ring_capacity_bytes\":" << s.staging_ring_capacity_bytes
                      << ",\"staging_fallback_allocations\":" << s.staging_fallback_allocations
                      << ",\"descriptor_pool_live\":" << s.descriptor_pool_live
                      << ",\"descriptor_pool_pages\":" << s.descriptor_pool_pages
                      << ",\"descriptor_pool_capacity\":" << s.descriptor_pool_capacity << "}\n";
            return 0;
        }
        if (allocator_only) {
            test_portable_vram_structures();
            test_heap_allocator_hardening();
            test_heap_size_classes();
            test_empty_chunk_reclamation();
            test_dirty_region_tracker();
            test_cpu_owned_memory();
            std::wcout << L"rhi_heap_allocator_test passed\n";
            return 0;
        }
        test_portable_vram_structures();
        test_heap_allocator_hardening();
        test_heap_size_classes();
        test_empty_chunk_reclamation();
        test_dirty_region_tracker();
        test_cpu_owned_memory();
        test_async_copy_ring_and_eviction(adapter);
        test_empty_chunk_reclamation_after_gpu_work(adapter);
        test_mip_eviction_reclaims_memory(adapter);
        test_deferred_eviction_lifetime(adapter);
        test_async_texture_streaming(adapter);
        test_tail_first_texture_promotion(adapter);
        test_small_placed_bc_tails(adapter);
        test_streaming_preflight(adapter);
        test_descriptor_pool_paging(adapter);
        test_budget_driven_mip_eviction(adapter);
        test_review_regressions(adapter);
        test_performance_monitoring(adapter);
        test_descriptor_pool_rebinding(adapter);
        test_mapped_memory_contract(adapter);
        if (validate) {
            // Device inside test_async_copy_ring_and_eviction destructs after GPU work, also verify fresh device validation:
            Device check_dev(adapter);
            check_dev.check_gpu_validation();
        }
        if (soak_seconds > 0.0) {
            stress_soak(adapter, soak_seconds);
        }
        std::wcout << L"rhi_memory_manager_test passed\n";
        return 0;
    } catch (const std::exception& err) {
        std::cerr << "rhi_memory_manager_test failed: " << err.what() << '\n';
        return 1;
    }
}

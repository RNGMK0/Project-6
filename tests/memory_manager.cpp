#include "project6/rhi.hpp"
#include "project6/vram_manager.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {

using namespace project6::rhi;

void require(bool cond, const char* msg) {
    if (!cond) {
        throw std::runtime_error(msg);
    }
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

    // 2. Simulate 4 GB VRAM budget pressure -> cold heap Evict + mip-tail clamping + hot MakeResident promotion.
    dev.advance_frame();
    dev.advance_frame();
    // Pin RT and keep last texture freshly touched on newer frame while streamed[0] stays cold at frame 1.
    dev.set_texture_pinned(rt, true);
    dev.touch_resource(streamed.back());

    // Trim aggressively (budget = 2 MiB) so cold chunks are genuinely evicted via ID3D12Device::Evict.
    const std::size_t evicted = dev.trim_vram_to_budget(2ULL * 1024ULL * 1024ULL);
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

}  // namespace

int main(int argc, char** argv) {
    Adapter adapter = Adapter::Warp;
    bool validate = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--hardware") {
            adapter = Adapter::Hardware;
        } else if (arg == "--warp") {
            adapter = Adapter::Warp;
        } else if (arg == "--validate") {
            validate = true;
        } else {
            std::cerr << "Unknown option: " << arg << '\n';
            return 2;
        }
    }
    try {
        if (validate) {
            Device::enable_gpu_validation();
        }
        test_portable_vram_structures();
        test_async_copy_ring_and_eviction(adapter);
        if (validate) {
            // Device inside test_async_copy_ring_and_eviction destructs after GPU work, also verify fresh device validation:
            Device check_dev(adapter);
            check_dev.check_gpu_validation();
        }
        std::wcout << L"rhi_memory_manager_test passed\n";
        return 0;
    } catch (const std::exception& err) {
        std::cerr << "rhi_memory_manager_test failed: " << err.what() << '\n';
        return 1;
    }
}

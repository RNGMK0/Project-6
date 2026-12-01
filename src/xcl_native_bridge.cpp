#include "project6/xcl_native_bridge.hpp"

#include "project6/native_submission_trace.hpp"
#include "project6/renderer_trace_recorder.hpp"
#include "project6/rhi.hpp"

#include <windows.h>
#include <d3d12.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

using project6::rage_runtime::native_buffer_trace_id;
using project6::rage_runtime::RendererTraceFence;
using project6::rage_runtime::RendererTraceRecorder;
using project6::rage_runtime::RendererTraceRecorderOptions;
using project6::rhi::Adapter;
using project6::rhi::Device;
using project6::rhi::DeviceOptions;
using project6::rhi::ExternalDeviceContract;
using project6::rhi::LowMemoryProfile;
using project6::rhi::TextureFormat;
using project6::rhi::TextureUsage;

std::uint64_t env_u64(const char* name, std::uint64_t fallback) {
    char buf[64]{};
    const DWORD n = GetEnvironmentVariableA(name, buf, static_cast<DWORD>(sizeof(buf)));
    if (n == 0 || n >= sizeof(buf)) {
        return fallback;
    }
    char* end = nullptr;
    const unsigned long long val = std::strtoull(buf, &end, 10);
    return (end != buf) ? static_cast<std::uint64_t>(val) : fallback;
}

bool seh_memcpy(void* dst, const void* src, std::size_t size) noexcept;

bool safe_has_readable_nonzero_data(std::uint64_t guest_va) noexcept {
    if (guest_va == 0ULL) {
        return false;
    }
    // Probe up to 256 bytes at the start of the guest allocation. Unmapped virtual placeholders
    // (or all-zero unpopulated pages waiting for DirectStorage streaming) stay on XCL's lazy
    // XCL_TEXTURE_LEVEL_PAGES=1 path at 0 MB until texels actually arrive.
    std::byte probe[256]{};
    if (!seh_memcpy(probe, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(guest_va)),
                    sizeof(probe))) {
        return false;
    }
    for (std::byte b : probe) {
        if (b != std::byte{0}) {
            return true;
        }
    }
    return false;
}

std::optional<TextureFormat> map_sampled_dxgi_format(
    std::uint32_t dxgi_format, bool& is_bc7, bool& is_block_compressed) noexcept {
    is_bc7 = false;
    is_block_compressed = true;
    switch (dxgi_format) {
    case 70U: return TextureFormat::Bc1Typeless;
    case 71U: return TextureFormat::Bc1Unorm;
    case 72U: return TextureFormat::Bc1Srgb;
    case 76U: return TextureFormat::Bc3Typeless;
    case 77U: return TextureFormat::Bc3Unorm;
    case 78U: return TextureFormat::Bc3Srgb;
    case 79U: return TextureFormat::Bc4Typeless;
    case 80U: return TextureFormat::Bc4Unorm;
    case 81U: return TextureFormat::Bc4Snorm;
    case 82U: return TextureFormat::Bc5Typeless;
    case 83U: return TextureFormat::Bc5Unorm;
    case 84U: return TextureFormat::Bc5Snorm;
    case 94U: return TextureFormat::Bc6hTypeless;
    case 95U: return TextureFormat::Bc6hUf16;
    case 96U: return TextureFormat::Bc6hSf16;
    case 97U: is_bc7 = true; return TextureFormat::Bc7Typeless;
    case 98U: is_bc7 = true; return TextureFormat::Bc7Unorm;
    case 99U: is_bc7 = true; return TextureFormat::Bc7Srgb;
    case 10U: is_block_compressed = false; return TextureFormat::Rgba16Float;
    case 27U: is_block_compressed = false; return TextureFormat::Rgba8Typeless;
    case 28U: is_block_compressed = false; return TextureFormat::Rgba8Unorm;
    case 29U: is_block_compressed = false; return TextureFormat::Rgba8Srgb;
    case 34U: is_block_compressed = false; return TextureFormat::Rg16Float;
    case 48U: is_block_compressed = false; return TextureFormat::Rg8Typeless;
    case 49U: is_block_compressed = false; return TextureFormat::Rg8Unorm;
    case 54U: is_block_compressed = false; return TextureFormat::R16Float;
    case 60U: is_block_compressed = false; return TextureFormat::R8Typeless;
    case 61U: is_block_compressed = false; return TextureFormat::R8Unorm;
    default: return std::nullopt;
    }
}

std::uint32_t compute_streaming_head_mips(
    std::uint32_t width, std::uint32_t height, std::uint32_t mip_levels,
    std::uint32_t tail_max_dim, std::uint32_t min_streaming_mips,
    bool is_block_compressed) noexcept {
    if (mip_levels < min_streaming_mips || std::max(width, height) <= tail_max_dim) {
        return 0U;
    }
    std::uint32_t head_mips = 0U;
    for (std::uint32_t m = 0U; m + 1U < mip_levels; ++m) {
        const std::uint32_t cur_max = std::max(std::max(1U, width >> m), std::max(1U, height >> m));
        if (cur_max <= tail_max_dim) {
            break;
        }
        const std::uint32_t next_w = std::max(1U, width >> (m + 1U));
        const std::uint32_t next_h = std::max(1U, height >> (m + 1U));
        if (is_block_compressed &&
            (next_w < 4U || next_h < 4U || (next_w % 4U) != 0U || (next_h % 4U) != 0U)) {
            break;
        }
        head_mips = m + 1U;
    }
    return head_mips;
}

struct AllocBucketKey {
    std::uint32_t category = 0;
    std::uint32_t dim = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t depth_or_array = 0;
    std::uint32_t mips = 0;
    std::uint32_t dxgi_format = 0;
    std::uint32_t samples = 0;
    std::uint32_t flags = 0;

    bool operator==(const AllocBucketKey& o) const noexcept {
        return category == o.category && dim == o.dim && width == o.width && height == o.height &&
               depth_or_array == o.depth_or_array && mips == o.mips &&
               dxgi_format == o.dxgi_format && samples == o.samples && flags == o.flags;
    }
};

struct AllocBucketKeyHash {
    std::size_t operator()(const AllocBucketKey& k) const noexcept {
        std::uint64_t h = 14695981039346656037ULL;
        const auto mix = [&](std::uint32_t v) {
            h ^= v;
            h *= 1099511628211ULL;
        };
        mix(k.category);
        mix(k.dim);
        mix(k.width);
        mix(k.height);
        mix(k.depth_or_array);
        mix(k.mips);
        mix(k.dxgi_format);
        mix(k.samples);
        mix(k.flags);
        return static_cast<std::size_t>(h);
    }
};

struct AllocBucketStats {
    std::uint64_t live_count = 0;
    std::uint64_t peak_count = 0;
    std::uint64_t total_created = 0;
    std::uint64_t total_released = 0;
    std::uint64_t live_bytes = 0;
    std::uint64_t peak_bytes = 0;
};

struct LiveAllocRecord {
    AllocBucketKey key{};
    std::uint64_t bytes = 0;
};

const char* category_name(std::uint32_t cat) noexcept {
    switch (cat) {
    case 1U: return "gpu_target";
    case 2U: return "sampled_pages";
    case 3U: return "sampled_committed";
    case 4U: return "sampled_p6";
    case 5U: return "committed_other";
    case 6U: return "heap_other";
    default: return "unknown";
    }
}

struct RoutedTexture {
    Device::Texture2D texture;
    std::uint64_t guest_va = 0ULL;
    std::uint32_t width = 0U;
    std::uint32_t height = 0U;
    std::uint32_t total_mips = 1U;
    std::uint32_t mip_offset = 0U;
    std::uint32_t dxgi_format = 0U;
    bool is_bc7 = false;
    bool tail_only = false;
};

std::string hex_rva(std::uint64_t rva) {
    std::ostringstream oss;
    oss << "0x" << std::hex << rva;
    return oss.str();
}

bool seh_memcpy(void* dst, const void* src, std::size_t size) noexcept {
    __try {
        std::memcpy(dst, src, size);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool safe_copy_guest_bytes(std::uint64_t guest_va, std::size_t size, std::vector<std::byte>& out) {
    if (guest_va == 0ULL || size == 0U || size > (4ULL << 20)) {
        return false;
    }
    out.resize(size);
    if (!seh_memcpy(out.data(),
                    reinterpret_cast<const void*>(static_cast<std::uintptr_t>(guest_va)), size)) {
        out.clear();
        return false;
    }
    return true;
}

struct ObservedCandidate {
    std::uint64_t guest_resource = 0ULL;
    std::uint64_t guest_va = 0ULL;
    std::uint64_t bytes = 0ULL;
    std::uint64_t caller_rva = 0ULL;
};

struct ActiveRoutedBuffer {
    std::optional<Device::Buffer> buffer;
    std::string buffer_id;
    std::uint64_t resource_id = 0ULL;
    std::uint32_t generation = 1U;
    std::uint64_t guest_resource = 0ULL;
    std::uint64_t guest_va = 0ULL;
    std::uint64_t native_gpu_va = 0ULL;
    std::uint64_t bytes = 0ULL;
    std::uint64_t caller_rva = 0ULL;
    std::uint64_t copy_fence = 0ULL;
    std::uint64_t waited_copy_fence = 0ULL;
    std::uint64_t direct_fence = 0ULL;
    std::uint64_t bound_list_ptr = 0ULL;
    std::uint64_t command_list_id = 0ULL;
    std::uint64_t submission_id = 0ULL;
    std::string frame_id;
    bool has_draw = false;
    std::uint32_t draw_count = 0U;
    std::uint32_t draw_instances = 0U;
    bool draw_indexed = false;
    std::uint64_t draw_pso = 0ULL;
    bool submitted = false;
    bool presented = false;
    bool reclaimed = false;
};

struct BridgeState {
    std::mutex mutex;
    void* raw_device = nullptr;
    void* raw_direct_queue = nullptr;
    void* raw_copy_queue = nullptr;
    std::unique_ptr<Device> device;
    std::ofstream trace_file;
    std::unique_ptr<RendererTraceRecorder> recorder;
    std::string session_id;
    std::uint64_t adopted_luid = 0ULL;
    std::uint64_t next_command_list_id = 1ULL;
    std::uint64_t next_submission_id = 1ULL;
    std::uint64_t frame_counter = 1ULL;
    std::vector<ObservedCandidate> candidates;
    std::optional<ActiveRoutedBuffer> active;
    std::atomic<bool> completed_lifecycle{false};

    // M11: Native BC1/BC7 placed-texture pool + RTX 3050 4 GB / 16 GB RAM low-memory profile.
    LowMemoryProfile profile = LowMemoryProfile::rtx3050_4gb_16gb();
    bool native_texture_routing = true;
    bool always_stream_tail = false;
    std::unordered_map<std::uintptr_t, RoutedTexture> routed_textures;
    P6XclTextureStats tex_stats{};
    // D3D12 may call back into profiling while a different thread holds the bridge mutex
    // inside the driver. This mutex protects metadata only and is never held across D3D12 calls.
    std::mutex profile_mutex;
    std::unordered_map<std::uintptr_t, LiveAllocRecord> profile_live;
    std::unordered_map<AllocBucketKey, AllocBucketStats, AllocBucketKeyHash> profile_buckets;

    void log_profiler_top_locked(const char* tag) {
        std::vector<std::pair<AllocBucketKey, AllocBucketStats>> rows;
        std::uint64_t cat_live_bytes[7]{};
        std::uint64_t cat_live_count[7]{};
        {
            const std::lock_guard lock(profile_mutex);
            if (profile_buckets.empty()) {
                return;
            }
            rows.reserve(profile_buckets.size());
            for (const auto& [k, v] : profile_buckets) {
                if (k.category < 7U) {
                    cat_live_bytes[k.category] += v.live_bytes;
                    cat_live_count[k.category] += v.live_count;
                }
                if (v.live_bytes >= (4ULL << 20U) || v.peak_bytes >= (16ULL << 20U)) {
                    rows.emplace_back(k, v);
                }
            }
        }
        std::sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) {
            if (a.second.live_bytes != b.second.live_bytes) {
                return a.second.live_bytes > b.second.live_bytes;
            }
            return a.second.peak_bytes > b.second.peak_bytes;
        });
        std::fprintf(
            stderr,
            "p6_prof[%s] frame=%llu totals(MB/cnt): gpu_target=%llu/%llu sampled_pages=%llu/%llu "
            "sampled_comm=%llu/%llu sampled_p6=%llu/%llu comm_other=%llu/%llu heap_other=%llu/%llu\n",
            tag, static_cast<unsigned long long>(frame_counter),
            static_cast<unsigned long long>(cat_live_bytes[1] >> 20U),
            static_cast<unsigned long long>(cat_live_count[1]),
            static_cast<unsigned long long>(cat_live_bytes[2] >> 20U),
            static_cast<unsigned long long>(cat_live_count[2]),
            static_cast<unsigned long long>(cat_live_bytes[3] >> 20U),
            static_cast<unsigned long long>(cat_live_count[3]),
            static_cast<unsigned long long>(cat_live_bytes[4] >> 20U),
            static_cast<unsigned long long>(cat_live_count[4]),
            static_cast<unsigned long long>(cat_live_bytes[5] >> 20U),
            static_cast<unsigned long long>(cat_live_count[5]),
            static_cast<unsigned long long>(cat_live_bytes[6] >> 20U),
            static_cast<unsigned long long>(cat_live_count[6]));
        const std::size_t limit = std::min<std::size_t>(rows.size(), 15U);
        for (std::size_t i = 0; i < limit; ++i) {
            const auto& [k, s] = rows[i];
            std::fprintf(
                stderr,
                "  p6_prof_top[%zu] cat=%s dim=%u %ux%ux%u mips=%u fmt=%u msaa=%u flags=0x%x "
                "live=%lluMB(%llu) peak=%lluMB(%llu) tot=%llu rel=%llu\n",
                i, category_name(k.category), k.dim, k.width, k.height, k.depth_or_array, k.mips,
                k.dxgi_format, k.samples, k.flags,
                static_cast<unsigned long long>(s.live_bytes >> 20U),
                static_cast<unsigned long long>(s.live_count),
                static_cast<unsigned long long>(s.peak_bytes >> 20U),
                static_cast<unsigned long long>(s.peak_count),
                static_cast<unsigned long long>(s.total_created),
                static_cast<unsigned long long>(s.total_released));
        }
        std::fflush(stderr);
    }

    void refresh_memory_peaks_locked(const project6::rhi::MemoryStats& ms) noexcept {
        tex_stats.heap_allocated_bytes = ms.heap_allocated_bytes;
        tex_stats.heap_reclaimed_bytes = ms.heap_reclaimed_bytes;
        tex_stats.mip_reclaimed_bytes = ms.mip_reclaimed_bytes;
        tex_stats.local_usage_bytes = ms.local_usage_bytes;
        tex_stats.local_budget_bytes = ms.local_budget_bytes;
        tex_stats.nonlocal_usage_bytes = ms.nonlocal_usage_bytes;
        tex_stats.nonlocal_budget_bytes = ms.nonlocal_budget_bytes;
        tex_stats.process_private_bytes = ms.process_private_bytes;
        tex_stats.peak_local_usage_bytes =
            std::max(tex_stats.peak_local_usage_bytes, ms.local_usage_bytes);
        tex_stats.peak_process_private_bytes =
            std::max(tex_stats.peak_process_private_bytes, ms.process_private_bytes);
    }

    void log_m11_telemetry_locked(const char* tag) {
        if (!device) {
            return;
        }
        const auto ms = device->memory_stats();
        refresh_memory_peaks_locked(ms);
        const auto mb = [](std::uint64_t b) { return b >> 20U; };
        std::fprintf(
            stderr,
            "p6_m11[%s] frame=%llu local=%llu/%lluMB(peak=%lluMB) nonlocal=%llu/%lluMB "
            "commit=%lluMB(peak=%lluMB) p6_heap=%lluMB(reclaimed=%lluMB) mip_reclaimed=%lluMB "
            "tex(live=%llu,tot=%llu,bc1=%llu,bc7=%llu,tail=%llu,full=%llu,rel=%llu,trims=%llu,srv_adj=%llu,prom=%llu,prom_deny=%llu)\n",
            tag, static_cast<unsigned long long>(frame_counter),
            static_cast<unsigned long long>(mb(ms.local_usage_bytes)),
            static_cast<unsigned long long>(mb(ms.local_budget_bytes)),
            static_cast<unsigned long long>(mb(tex_stats.peak_local_usage_bytes)),
            static_cast<unsigned long long>(mb(ms.nonlocal_usage_bytes)),
            static_cast<unsigned long long>(mb(ms.nonlocal_budget_bytes)),
            static_cast<unsigned long long>(mb(ms.process_private_bytes)),
            static_cast<unsigned long long>(mb(tex_stats.peak_process_private_bytes)),
            static_cast<unsigned long long>(mb(ms.heap_allocated_bytes)),
            static_cast<unsigned long long>(mb(ms.heap_reclaimed_bytes)),
            static_cast<unsigned long long>(mb(ms.mip_reclaimed_bytes)),
            static_cast<unsigned long long>(tex_stats.routed_live),
            static_cast<unsigned long long>(tex_stats.routed_total),
            static_cast<unsigned long long>(tex_stats.routed_bc1),
            static_cast<unsigned long long>(tex_stats.routed_bc7),
            static_cast<unsigned long long>(tex_stats.streaming_tail_created),
            static_cast<unsigned long long>(tex_stats.full_res_created),
            static_cast<unsigned long long>(tex_stats.released_total),
            static_cast<unsigned long long>(tex_stats.pressure_trims),
            static_cast<unsigned long long>(tex_stats.srv_adjustments),
            static_cast<unsigned long long>(tex_stats.promoted_total),
            static_cast<unsigned long long>(tex_stats.promoted_denied_pressure));
        std::fflush(stderr);
    }

    const ObservedCandidate* find_candidate_for_span(std::uint64_t va, std::uint64_t size) const {
        for (auto it = candidates.rbegin(); it != candidates.rend(); ++it) {
            if (va >= it->guest_va && (va - it->guest_va) + size <= it->bytes) {
                return &(*it);
            }
        }
        return nullptr;
    }

    void try_reclaim_locked(bool force_wait) {
        if (!active || !active->submitted || active->reclaimed || !device || !recorder) {
            return;
        }
        if (force_wait) {
            if (active->copy_fence > 0ULL) {
                device->wait_copy_fence(active->copy_fence);
            }
            if (active->direct_fence > 0ULL) {
                device->wait_fence(active->direct_fence);
            }
        }
        const auto sync = device->queue_sync_stats();
        const bool copy_done = active->copy_fence == 0ULL || sync.copy_completed >= active->copy_fence;
        const bool direct_done =
            active->direct_fence == 0ULL || sync.direct_completed >= active->direct_fence;
        if (!copy_done || !direct_done) {
            return;
        }

        if (active->copy_fence > 0ULL) {
            recorder->buffer_fence_completed(active->buffer_id, active->generation,
                                             RendererTraceFence{"copy-0", active->copy_fence});
        }
        if (active->direct_fence > 0ULL) {
            recorder->buffer_fence_completed(active->buffer_id, active->generation,
                                             RendererTraceFence{"direct-0", active->direct_fence});
        }
        recorder->buffer_release_requested(active->buffer_id, active->generation,
                                           hex_rva(active->caller_rva),
                                           "live_post_fence_retirement");
        // Release the native Project 6 buffer only AFTER both fences completed.
        active->buffer.reset();
        recorder->buffer_reclaimed(active->buffer_id, active->generation,
                                   RendererTraceFence{"direct-0", active->direct_fence});
        recorder->flush();
        active->reclaimed = true;
        if (active->has_draw && active->presented) {
            completed_lifecycle.store(true, std::memory_order_release);
        }
    }
};

BridgeState& bridge() {
    static BridgeState instance;
    return instance;
}

} // namespace

extern "C" {

int p6_xcl_adopt_device(void* d3d12_device, void* direct_queue, void* copy_queue,
                        const char* trace_path, const char* title_sha256, const char* run_id,
                        const char* origin_kind, int require_hardware) {
    if (!d3d12_device || !direct_queue || !trace_path || trace_path[0] == '\0') {
        return 0;
    }
    auto& state = bridge();
    const std::lock_guard lock(state.mutex);
    if (state.device) {
        return state.raw_device == d3d12_device ? 1 : 0;
    }
    try {
        LowMemoryProfile profile = LowMemoryProfile::rtx3050_4gb_16gb();
        const std::uint64_t budget_mb = env_u64("P6_VRAM_BUDGET_MB", 0ULL);
        if (budget_mb > 0ULL) {
            profile.vram_budget_bytes = budget_mb * 1024ULL * 1024ULL;
        }
        const std::uint64_t hw_pct = env_u64("P6_VRAM_HIGH_WATER_PCT", 0ULL);
        if (hw_pct >= 50ULL && hw_pct <= 95ULL) {
            profile.vram_high_water_percent = static_cast<std::uint32_t>(hw_pct);
        }
        const std::uint64_t commit_mb = env_u64("P6_COMMIT_WATERMARK_MB", 0ULL);
        if (commit_mb > 0ULL) {
            profile.system_commit_high_water_bytes = commit_mb * 1024ULL * 1024ULL;
        }
        const std::uint64_t tail_dim = env_u64("P6_TAIL_MAX_DIM", 0ULL);
        if (tail_dim >= 32ULL && tail_dim <= 512ULL) {
            profile.streaming_tail_max_dim = static_cast<std::uint32_t>(tail_dim);
        }
        state.profile = profile;
        state.native_texture_routing = (env_u64("P6_NATIVE_TEXTURE_ROUTING", 1ULL) != 0ULL);
        state.always_stream_tail = (env_u64("P6_ALWAYS_STREAM_TAIL", 0ULL) != 0ULL);
        state.tex_stats = {};
        state.routed_textures.clear();

        DeviceOptions options = profile.to_device_options(/*enable_pipeline_cache=*/false);

        ExternalDeviceContract contract{};
        contract.device = static_cast<ID3D12Device*>(d3d12_device);
        contract.direct_queue = static_cast<ID3D12CommandQueue*>(direct_queue);
        contract.copy_queue = static_cast<ID3D12CommandQueue*>(copy_queue);
        contract.require_hardware = (require_hardware != 0);

        const Adapter expected = (require_hardware != 0) ? Adapter::Hardware : Adapter::Warp;
        std::unique_ptr<Device> adopted(new Device(Device::adopt(expected, contract, options)));
        const auto& info = adopted->adapter_info();

        state.trace_file.open(trace_path, std::ios::binary | std::ios::trunc);
        if (!state.trace_file.is_open()) {
            return 0;
        }
        RendererTraceRecorderOptions rec_opts;
        rec_opts.session_id = (run_id && run_id[0] != '\0') ? std::string(run_id)
                                                            : std::string("xcl-live-native-0001");
        rec_opts.origin_id = "xcl-cooperative-native-bridge";
        rec_opts.capture_run_id = rec_opts.session_id;
        rec_opts.origin_kind = (origin_kind && origin_kind[0] != '\0')
                                   ? std::string(origin_kind)
                                   : std::string("live_session");
        rec_opts.build_id = (title_sha256 && title_sha256[0] != '\0')
                                ? (std::string("sha256:") + title_sha256)
                                : std::string("sha256:unknown");
        rec_opts.source =
            "project6-xcl-native-bridge:luid=" + std::to_string(info.luid) +
            ":vendor=" + std::to_string(info.vendor_id) +
            ":device=" + std::to_string(info.device_id);

        state.session_id = rec_opts.session_id;
        state.recorder = std::make_unique<RendererTraceRecorder>(state.trace_file, rec_opts);
        state.recorder->flush();
        state.raw_device = d3d12_device;
        state.raw_direct_queue = direct_queue;
        state.raw_copy_queue = copy_queue;
        state.adopted_luid = info.luid;
        state.device = std::move(adopted);
        return 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "p6_xcl_adopt_device failed: %s\n", e.what());
        return 0;
    } catch (...) {
        std::fprintf(stderr, "p6_xcl_adopt_device failed with unknown exception\n");
        return 0;
    }
}

void p6_xcl_on_buffer_created(void* d3d12_device, void* guest_resource, std::uint64_t guest_va,
                              std::uint64_t bytes, std::uint64_t caller_rva) {
    if (!d3d12_device || !guest_resource || guest_va == 0ULL || bytes < 16ULL) {
        return;
    }
    auto& state = bridge();
    const std::lock_guard lock(state.mutex);
    if (!state.device || state.raw_device != d3d12_device) {
        return;
    }
    if (state.candidates.size() >= 4096U) {
        return;
    }
    state.candidates.push_back(ObservedCandidate{
        reinterpret_cast<std::uintptr_t>(guest_resource), guest_va, bytes, caller_rva});
}

int p6_xcl_on_ia_buffer_bind(void* command_list, std::uint64_t guest_va, std::uint32_t size_bytes,
                             std::uint32_t /*is_index_buffer*/, std::uint64_t* out_native_gpu_va) {
    if (!command_list || guest_va == 0ULL || size_bytes == 0U || !out_native_gpu_va) {
        return 0;
    }
    auto& state = bridge();
    const std::lock_guard lock(state.mutex);
    if (!state.device || !state.recorder) {
        return 0;
    }
    // If we already routed a buffer and it has not yet been submitted with a real draw, allow
    // re-binding the same guest buffer on a new command list until a real draw consumes it.
    if (state.active.has_value()) {
        if (!state.active->submitted && !state.active->has_draw &&
            state.active->guest_va == guest_va && state.active->bytes == size_bytes) {
            state.active->bound_list_ptr = reinterpret_cast<std::uintptr_t>(command_list);
            state.active->command_list_id = state.next_command_list_id++;
            *out_native_gpu_va = state.active->native_gpu_va;
            return 1;
        }
        return 0;
    }
    if (size_bytes < 16U || size_bytes > (1U << 20)) {
        return 0;
    }
    const auto* cand = state.find_candidate_for_span(guest_va, size_bytes);
    if (!cand) {
        return 0;
    }
    std::vector<std::byte> live_bytes;
    if (!safe_copy_guest_bytes(guest_va, size_bytes, live_bytes)) {
        return 0;
    }
    const bool has_nonzero = std::any_of(
        live_bytes.begin(), live_bytes.end(), [](std::byte b) { return b != std::byte{0}; });
    if (!has_nonzero) {
        return 0;
    }

    try {
        auto native_buf = state.device->create_buffer(size_bytes);
        const std::uint64_t native_va = native_buf.gpu_virtual_address();
        if (native_va == 0ULL) {
            return 0;
        }
        state.device->enqueue_upload(native_buf, 0U, live_bytes);
        const auto sync = state.device->queue_sync_stats();

        ActiveRoutedBuffer routed{};
        routed.resource_id = native_buf.resource_id();
        routed.generation = native_buf.generation();
        routed.buffer_id = native_buffer_trace_id(routed.resource_id);
        routed.guest_resource = cand->guest_resource;
        routed.guest_va = guest_va;
        routed.native_gpu_va = native_va;
        routed.bytes = size_bytes;
        routed.caller_rva = cand->caller_rva;
        routed.copy_fence = sync.copy_submitted;
        routed.bound_list_ptr = reinterpret_cast<std::uintptr_t>(command_list);
        routed.command_list_id = state.next_command_list_id++;
        routed.buffer = std::move(native_buf);

        state.recorder->buffer_created(routed.buffer_id, routed.generation, routed.resource_id,
                                       routed.guest_va, routed.native_gpu_va,
                                       hex_rva(routed.caller_rva));
        state.recorder->buffer_upload(routed.buffer_id, routed.generation, "copy-0", "copy",
                                      RendererTraceFence{"copy-0", routed.copy_fence},
                                      "copy-sub-" + std::to_string(routed.copy_fence));
        state.recorder->flush();

        *out_native_gpu_va = native_va;
        state.active = std::move(routed);
        return 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "p6_xcl_on_ia_buffer_bind failed: %s\n", e.what());
        return 0;
    } catch (...) {
        return 0;
    }
}

void p6_xcl_on_draw(void* command_list, std::uint32_t vertex_or_index_count,
                    std::uint32_t instance_count, std::uint32_t indexed, std::uint64_t pso_ptr) {
    if (!command_list || vertex_or_index_count == 0U) {
        return;
    }
    auto& state = bridge();
    const std::lock_guard lock(state.mutex);
    if (!state.active || state.active->submitted || state.active->has_draw) {
        return;
    }
    if (state.active->bound_list_ptr != reinterpret_cast<std::uintptr_t>(command_list)) {
        return;
    }
    state.active->has_draw = true;
    state.active->draw_count = vertex_or_index_count;
    state.active->draw_instances = instance_count;
    state.active->draw_indexed = (indexed != 0U);
    state.active->draw_pso = pso_ptr;
}

void p6_xcl_on_before_execute(void* queue, void* const* lists, std::uint32_t list_count) {
    if (!queue || !lists || list_count == 0U) {
        return;
    }
    auto& state = bridge();
    const std::lock_guard lock(state.mutex);
    if (!state.device || !state.active || state.active->submitted || !state.active->buffer) {
        return;
    }
    if (queue != state.raw_direct_queue) {
        return;
    }
    bool matches = false;
    for (std::uint32_t i = 0; i < list_count; ++i) {
        if (reinterpret_cast<std::uintptr_t>(lists[i]) == state.active->bound_list_ptr) {
            matches = true;
            break;
        }
    }
    if (!matches) {
        return;
    }
    // If this command list bound the buffer but executed no real draw (e.g. deferred PSO stand-in
    // on an early frame), keep the native buffer live for the next command list that actually draws.
    if (!state.active->has_draw) {
        return;
    }
    try {
        state.active->waited_copy_fence =
            state.device->ensure_buffer_copy_synced_for_direct(*state.active->buffer);
    } catch (...) {
    }
}

void p6_xcl_on_after_execute(void* queue, void* const* lists, std::uint32_t list_count) {
    if (!queue || !lists || list_count == 0U) {
        return;
    }
    auto& state = bridge();
    const std::lock_guard lock(state.mutex);
    if (!state.device || !state.recorder || !state.active || state.active->submitted ||
        !state.active->buffer) {
        return;
    }
    if (queue != state.raw_direct_queue) {
        return;
    }
    bool matches = false;
    for (std::uint32_t i = 0; i < list_count; ++i) {
        if (reinterpret_cast<std::uintptr_t>(lists[i]) == state.active->bound_list_ptr) {
            matches = true;
            break;
        }
    }
    if (!matches) {
        return;
    }
    // If this command list bound the buffer but executed no real draw (e.g. deferred PSO stand-in
    // on an early frame), keep the native buffer live for the next command list that actually draws.
    if (!state.active->has_draw) {
        return;
    }
    try {
        const std::uint64_t direct_fence =
            state.device->signal_external_direct_submission(*state.active->buffer);
        const std::uint64_t sub_id = state.next_submission_id++;
        const std::string sub_str = std::to_string(sub_id);
        const std::string cl_str = std::to_string(state.active->command_list_id);
        const std::string frame_id = "frame-" + std::to_string(state.frame_counter);

        state.active->direct_fence = direct_fence;
        state.active->submission_id = sub_id;
        state.active->frame_id = frame_id;
        state.active->submitted = true;

        const RendererTraceFence copy_fence{"copy-0", state.active->copy_fence};
        const RendererTraceFence direct_tf{"direct-0", direct_fence};
        if (state.active->waited_copy_fence > 0ULL) {
            state.recorder->buffer_synchronize(state.active->buffer_id, state.active->generation,
                                               "copy-0", "direct-0", copy_fence, direct_tf);
        } else if (state.active->copy_fence > 0ULL) {
            state.device->wait_copy_fence(state.active->copy_fence);
            state.recorder->buffer_wait_observed(state.active->buffer_id, state.active->generation,
                                                 "cpu", copy_fence);
        }

        state.recorder->buffer_bind(state.active->buffer_id, state.active->generation, "direct-0",
                                    "direct", cl_str, frame_id, sub_str);
        if (state.active->has_draw) {
            state.recorder->draw(state.session_id, sub_str, frame_id, "direct-0", cl_str,
                                 "draw-1", state.active->draw_count, state.active->draw_instances,
                                 state.active->draw_indexed, state.active->draw_pso,
                                 state.active->buffer_id);
        }
        state.recorder->command_list_submitted(state.session_id, sub_str, frame_id, "direct-0",
                                               "direct", cl_str, direct_tf, state.adopted_luid);
        state.recorder->buffer_last_use(state.active->buffer_id, state.active->generation,
                                        "direct-0", direct_tf, sub_str);
        state.recorder->flush();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "p6_xcl_on_after_execute failed: %s\n", e.what());
    } catch (...) {
    }
}

void p6_xcl_on_present(void* queue, std::int32_t original_hresult) {
    try {
        auto& state = bridge();
        const std::lock_guard lock(state.mutex);
        if (!state.device || !state.recorder) {
            return;
        }
        ++state.frame_counter;
        state.device->advance_frame();
        if ((state.frame_counter % 30ULL) == 0ULL) {
            (void)state.device->reclaim_empty_heap_chunks();
        }
        if ((state.frame_counter % 300ULL) == 0ULL) {
            state.log_m11_telemetry_locked("present");
        }
        if ((state.frame_counter % 600ULL) == 0ULL) {
            state.log_profiler_top_locked("present");
        }
        if (!state.active || !state.active->submitted) {
            return;
        }
        if (queue != nullptr && queue != state.raw_direct_queue) {
            return;
        }
        if (!state.active->presented) {
            const char* status = "success";
            if (original_hresult == static_cast<std::int32_t>(0x087A0001)) {
                status = "occluded";
            } else if (original_hresult < 0) {
                status = "failed";
            }
            state.recorder->present(state.session_id, std::to_string(state.active->submission_id),
                                    state.active->frame_id, "direct-0", status, original_hresult,
                                    "present-1", "project6_bound_frame");
            state.recorder->flush();
            state.active->presented = true;
        }
        state.try_reclaim_locked(false);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "p6_xcl_on_present caught exception: %s\n", e.what());
        std::fflush(stderr);
    } catch (...) {
        std::fprintf(stderr, "p6_xcl_on_present caught unknown exception\n");
        std::fflush(stderr);
    }
}

void p6_xcl_shutdown() {
    try {
        auto& state = bridge();
        const std::lock_guard lock(state.mutex);
        if (state.device) {
            state.log_m11_telemetry_locked("shutdown");
            state.log_profiler_top_locked("shutdown");
            const auto dred = state.device->capture_dred_diagnostics();
            std::fprintf(stderr, "p6_m11[dred] %s\n", dred.c_str());
            std::fflush(stderr);
        }
        if (state.device && state.active) {
            state.try_reclaim_locked(true);
        }
        if (state.recorder) {
            state.recorder->flush();
            state.recorder.reset();
        }
        if (state.trace_file.is_open()) {
            state.trace_file.close();
        }
        state.routed_textures.clear();
        state.tex_stats.routed_live = 0ULL;
        state.active.reset();
        state.candidates.clear();
        state.device.reset();
        state.raw_device = nullptr;
        state.raw_direct_queue = nullptr;
        state.raw_copy_queue = nullptr;
        state.adopted_luid = 0ULL;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "p6_xcl_shutdown caught exception: %s\n", e.what());
        std::fflush(stderr);
    } catch (...) {
    }
}

std::uint64_t p6_xcl_adopted_luid() {
    auto& state = bridge();
    const std::lock_guard lock(state.mutex);
    return state.adopted_luid;
}

int p6_xcl_has_completed_lifecycle() {
    return bridge().completed_lifecycle.load(std::memory_order_acquire) ? 1 : 0;
}

int p6_xcl_try_create_placed_texture(
    void* d3d12_device, std::uint64_t guest_va, std::uint32_t width, std::uint32_t height,
    std::uint32_t mip_levels, std::uint32_t dxgi_format, std::uint32_t initial_state,
    std::uint64_t /*caller_rva*/, void** out_d3d12_resource, std::uint32_t* out_mip_offset) {
    if (!d3d12_device || !out_d3d12_resource || !out_mip_offset || width == 0U || height == 0U ||
        mip_levels == 0U) {
        return 0;
    }
    bool is_bc7 = false;
    bool is_bc = true;
    const auto fmt = map_sampled_dxgi_format(dxgi_format, is_bc7, is_bc);
    if (!fmt.has_value()) {
        return 0;
    }
    if (is_bc && (width < 4U || height < 4U || (width % 4U) != 0U || (height % 4U) != 0U)) {
        return 0;
    }
    const auto max_mips = static_cast<std::uint32_t>(std::bit_width(std::max(width, height)));
    if (mip_levels > max_mips) {
        return 0;
    }

    auto& state = bridge();
    const std::lock_guard lock(state.mutex);
    if (!state.device || state.raw_device != d3d12_device || !state.native_texture_routing) {
        return 0;
    }

    const std::uint32_t head_mips = compute_streaming_head_mips(
        width, height, mip_levels, state.profile.streaming_tail_max_dim,
        state.profile.min_streaming_mips, is_bc);
    const bool large_streaming_bc = is_bc && head_mips > 0U && std::max(width, height) >= 512U;

    // Keep small (<512) unmapped virtual texture placeholders on XCL's 0 MB lazy path until
    // DirectStorage populates them. Large (>=512) BC textures are always routed to Project 6's
    // <=128x128 streaming mip tail (~16 KB each instead of 2-8 MB) so subsequent DirectStorage
    // mip-0/1/2 streaming cannot blow past the 4 GB RTX 3050 VRAM budget into E_OUTOFMEMORY.
    if (!large_streaming_bc && env_u64("P6_ROUTE_UNPOPULATED_TEXTURES", 0ULL) == 0ULL &&
        !safe_has_readable_nonzero_data(guest_va)) {
        return 0;
    }

    try {
        auto ms = state.device->memory_stats();
        state.refresh_memory_peaks_locked(ms);

        const std::uint64_t effective_budget =
            (ms.local_budget_bytes > 0ULL)
                ? std::min(state.profile.vram_budget_bytes, ms.local_budget_bytes)
                : state.profile.vram_budget_bytes;
        const std::uint64_t high_water =
            (effective_budget * state.profile.vram_high_water_percent) / 100ULL;

        auto is_under_pressure = [&](const project6::rhi::MemoryStats& s) {
            return (s.local_usage_bytes >= high_water) ||
                   (s.heap_allocated_bytes >= high_water) ||
                   (s.process_private_bytes >= state.profile.system_commit_high_water_bytes);
        };

        bool pressure = is_under_pressure(ms);
        if (pressure) {
            // Safely return truly empty heap chunks whose quiescence fences have completed.
            // Do NOT call Device::trim_vram_to_budget() / ID3D12Device::Evict() on heaps holding
            // live textures sampled by external XCL command lists, as external command lists do
            // not call MakeResident before DrawIndexed (which would trigger a DRED GPU page fault).
            (void)state.device->reclaim_empty_heap_chunks();
            ++state.tex_stats.pressure_trims;
            ms = state.device->memory_stats();
            state.refresh_memory_peaks_locked(ms);
            pressure = is_under_pressure(ms);
        }

        const bool use_tail =
            (head_mips > 0U) && (large_streaming_bc || state.always_stream_tail || pressure);

        // When VRAM headroom is plentiful (<55% of budget and <256 MB in P6 heap) and the
        // texture already holds populated guest bytes, allow 512x512 textures to start at a
        // 256x256 resident tail (1 mip higher) rather than capping permanently at 128x128.
        std::uint32_t effective_head_mips = head_mips;
        const bool dynamic_promo = (env_u64("P6_DYNAMIC_MIP_PROMOTION", 1ULL) != 0ULL);
        const std::uint64_t promote_water = (effective_budget * 55ULL) / 100ULL;
        const bool has_headroom = dynamic_promo && !state.always_stream_tail && !pressure &&
            ms.local_usage_bytes < promote_water &&
            ms.heap_allocated_bytes < (256ULL << 20U) &&
            ms.process_private_bytes < state.profile.system_commit_high_water_bytes;
        if (use_tail && has_headroom && effective_head_mips > 1U &&
            std::max(width, height) <= 512U && safe_has_readable_nonzero_data(guest_va)) {
            --effective_head_mips;
        }

        Device::Texture2D tex = use_tail
            ? state.device->create_streaming_texture2d_tail(
                  width, height, *fmt, effective_head_mips, mip_levels, initial_state)
            : state.device->create_texture2d(
                  width, height, *fmt, TextureUsage::Sampled, mip_levels, initial_state);

        // Pin the live externally-bound texture so residency trimming never Evict()s its heap
        // out from under an external engine command list.
        state.device->set_texture_pinned(tex, true);

        ID3D12Resource* raw_res = tex.active_native_resource();
        if (!raw_res) {
            return 0;
        }
        const std::uint32_t mip_offset = tex.active_mip_offset();
        state.refresh_memory_peaks_locked(state.device->memory_stats());

        RoutedTexture entry{
            std::move(tex), guest_va, width, height, mip_levels, mip_offset, dxgi_format, is_bc7,
            use_tail,
        };
        const bool inserted =
            state.routed_textures.emplace(reinterpret_cast<std::uintptr_t>(raw_res), std::move(entry)).second;
        if (!inserted) {
            return 0;
        }
        raw_res->AddRef();
        if (use_tail) {
            ++state.tex_stats.streaming_tail_created;
        } else {
            ++state.tex_stats.full_res_created;
        }
        ++state.tex_stats.routed_total;
        state.tex_stats.routed_live = state.routed_textures.size();
        if (is_bc7) {
            ++state.tex_stats.routed_bc7;
        } else {
            ++state.tex_stats.routed_bc1;
        }
        *out_d3d12_resource = raw_res;
        *out_mip_offset = mip_offset;
        return 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "p6_xcl_try_create_placed_texture(%ux%u mips=%u fmt=%u) failed: %s\n",
                     width, height, mip_levels, dxgi_format, e.what());
        return 0;
    } catch (...) {
        return 0;
    }
}

int p6_xcl_on_texture_srv_create(
    void* d3d12_resource, std::uint32_t* inout_most_detailed_mip,
    std::uint32_t* inout_mip_levels) {
    if (!d3d12_resource) {
        return 0;
    }
    try {
        auto& state = bridge();
        const std::lock_guard lock(state.mutex);
        if (!state.device) {
            return 0;
        }
        const auto it =
            state.routed_textures.find(reinterpret_cast<std::uintptr_t>(d3d12_resource));
        if (it == state.routed_textures.end()) {
            return 0;
        }
        state.device->touch_resource(it->second.texture);
        const std::uint32_t offset = it->second.mip_offset;
        const std::uint32_t active_mips = it->second.texture.active_mip_count();
        if (offset > 0U && active_mips > 0U) {
            if (inout_most_detailed_mip) {
                const std::uint32_t orig_most = *inout_most_detailed_mip;
                const std::uint32_t adj_most = (orig_most > offset) ? (orig_most - offset) : 0U;
                *inout_most_detailed_mip = std::min(adj_most, active_mips - 1U);
                if (inout_mip_levels && *inout_mip_levels != 0xFFFFFFFFU) {
                    const std::uint32_t max_avail = active_mips - *inout_most_detailed_mip;
                    *inout_mip_levels = std::max(1U, std::min(*inout_mip_levels, max_avail));
                }
            }
            ++state.tex_stats.srv_adjustments;
        }
        return 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "p6_xcl_on_texture_srv_create caught exception: %s\n", e.what());
        std::fflush(stderr);
        return 0;
    } catch (...) {
        return 0;
    }
}

int p6_xcl_map_texture_subresource(
    void* d3d12_resource, std::uint32_t original_subresource,
    std::uint32_t* out_native_subresource) {
    if (!d3d12_resource || !out_native_subresource) {
        return 0;
    }
    try {
        auto& state = bridge();
        const std::lock_guard lock(state.mutex);
        const auto it =
            state.routed_textures.find(reinterpret_cast<std::uintptr_t>(d3d12_resource));
        if (it == state.routed_textures.end()) {
            return 0;
        }
        constexpr std::uint32_t kAllSubresources = 0xFFFFFFFFU;
        if (original_subresource == kAllSubresources) {
            *out_native_subresource = kAllSubresources;
            return 1;
        }
        const std::uint32_t console_mips = std::max(1U, it->second.total_mips);
        const std::uint32_t offset = it->second.mip_offset;
        const std::uint32_t active_mips = std::max(1U, it->second.texture.active_mip_count());
        const std::uint32_t orig_mip = original_subresource % console_mips;
        const std::uint32_t orig_slice = original_subresource / console_mips;
        if (orig_mip < offset) {
            return -1;
        }
        const std::uint32_t native_mip = orig_mip - offset;
        if (native_mip >= active_mips) {
            return -1;
        }
        *out_native_subresource = orig_slice * active_mips + native_mip;
        return 1;
    } catch (...) {
        return 0;
    }
}

int p6_xcl_on_texture_released(void* d3d12_resource) {
    if (!d3d12_resource) {
        return 0;
    }
    try {
        auto& state = bridge();
        const std::lock_guard lock(state.mutex);
        const auto it =
            state.routed_textures.find(reinterpret_cast<std::uintptr_t>(d3d12_resource));
        if (it == state.routed_textures.end()) {
            return 0;
        }
        // Erasing destroys Device::Texture2D, which schedules fence-gated deferred reclamation of
        // both the ComPtr<ID3D12Resource> and its HeapSuballocator block.
        state.routed_textures.erase(it);
        ++state.tex_stats.released_total;
        state.tex_stats.routed_live = state.routed_textures.size();
        if (state.device && (state.tex_stats.released_total % 16ULL) == 0ULL) {
            (void)state.device->reclaim_empty_heap_chunks();
        }
        return 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "p6_xcl_on_texture_released caught exception: %s\n", e.what());
        std::fflush(stderr);
        return 0;
    } catch (...) {
        return 0;
    }
}

int p6_xcl_try_promote_texture(
    void* d3d12_resource, std::uint32_t target_mip, const void* mip_bytes,
    std::uint64_t mip_byte_size, void** out_new_d3d12_resource, std::uint32_t* out_new_mip_offset) {
    if (!d3d12_resource || !mip_bytes || mip_byte_size == 0U ||
        !out_new_d3d12_resource || !out_new_mip_offset) {
        return 0;
    }
    try {
        auto& state = bridge();
        const std::lock_guard lock(state.mutex);
        if (!state.device) {
            return 0;
        }
        const auto key = reinterpret_cast<std::uintptr_t>(d3d12_resource);
        const auto it = state.routed_textures.find(key);
        if (it == state.routed_textures.end() || !it->second.tail_only ||
            it->second.texture.high_mips_resident()) {
            return 0;
        }
        auto ms = state.device->memory_stats();
        state.refresh_memory_peaks_locked(ms);
        const std::uint64_t effective_budget =
            (ms.local_budget_bytes > 0ULL)
                ? std::min(state.profile.vram_budget_bytes, ms.local_budget_bytes)
                : state.profile.vram_budget_bytes;
        const std::uint64_t high_water =
            (effective_budget * state.profile.vram_high_water_percent) / 100ULL;
        const std::uint64_t est_head_bytes = static_cast<std::uint64_t>(mip_byte_size) * 2ULL;
        if (ms.local_usage_bytes + est_head_bytes >= high_water ||
            ms.heap_allocated_bytes + est_head_bytes >= high_water ||
            ms.process_private_bytes >= state.profile.system_commit_high_water_bytes) {
            ++state.tex_stats.promoted_denied_pressure;
            return 0;
        }

        const project6::rhi::TextureMipUpload upload{
            target_mip,
            std::span<const std::byte>(reinterpret_cast<const std::byte*>(mip_bytes), mip_byte_size),
        };
        const std::uint64_t copy_fence =
            state.device->stream_texture_mips(it->second.texture, {&upload, 1U});
        state.device->wait_copy_fence(copy_fence);
        state.device->set_texture_pinned(it->second.texture, true);

        ID3D12Resource* new_res = it->second.texture.active_native_resource();
        if (!new_res) {
            return 0;
        }
        const std::uint32_t new_offset = it->second.texture.active_mip_offset();
        it->second.mip_offset = new_offset;
        it->second.tail_only = !it->second.texture.high_mips_resident();

        const auto new_key = reinterpret_cast<std::uintptr_t>(new_res);
        if (new_key != key) {
            auto node = state.routed_textures.extract(it);
            node.key() = new_key;
            state.routed_textures.insert(std::move(node));
        }
        new_res->AddRef();
        ++state.tex_stats.promoted_total;
        state.refresh_memory_peaks_locked(state.device->memory_stats());
        *out_new_d3d12_resource = new_res;
        *out_new_mip_offset = new_offset;
        return 1;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "p6_xcl_try_promote_texture caught exception: %s\n", e.what());
        std::fflush(stderr);
        return 0;
    } catch (...) {
        return 0;
    }
}

void p6_xcl_get_texture_stats(P6XclTextureStats* out_stats) {
    if (!out_stats) {
        return;
    }
    auto& state = bridge();
    const std::lock_guard lock(state.mutex);
    if (state.device) {
        state.refresh_memory_peaks_locked(state.device->memory_stats());
    }
    *out_stats = state.tex_stats;
}

std::uint32_t p6_xcl_capture_dred_diagnostics(char* out_buf, std::uint32_t buf_bytes) {
    if (!out_buf || buf_bytes == 0U) {
        return 0U;
    }
    auto& state = bridge();
    const std::lock_guard lock(state.mutex);
    const std::string diag =
        state.device ? state.device->capture_dred_diagnostics() : std::string("device=not_adopted");
    const std::size_t copy_len =
        std::min<std::size_t>(diag.size(), static_cast<std::size_t>(buf_bytes - 1U));
    std::memcpy(out_buf, diag.data(), copy_len);
    out_buf[copy_len] = '\0';
    return static_cast<std::uint32_t>(copy_len);
}

void p6_xcl_profile_allocation(
    void* resource, std::uint32_t category, std::uint32_t dim, std::uint32_t width,
    std::uint32_t height, std::uint32_t depth_or_array, std::uint32_t mips,
    std::uint32_t dxgi_format, std::uint32_t samples, std::uint32_t flags,
    std::uint64_t estimated_bytes) {
    if (!resource) {
        return;
    }
    try {
        auto& state = bridge();
        const std::lock_guard lock(state.profile_mutex);
        const auto ptr = reinterpret_cast<std::uintptr_t>(resource);
        if (const auto prev = state.profile_live.find(ptr); prev != state.profile_live.end()) {
            auto& ps = state.profile_buckets[prev->second.key];
            if (ps.live_count > 0U) --ps.live_count;
            ps.live_bytes = (ps.live_bytes >= prev->second.bytes) ? (ps.live_bytes - prev->second.bytes) : 0ULL;
            state.profile_live.erase(prev);
        }
        const AllocBucketKey key{
            category, dim, width, height, depth_or_array, mips, dxgi_format, samples, flags};
        state.profile_live.emplace(ptr, LiveAllocRecord{key, estimated_bytes});
        auto& st = state.profile_buckets[key];
        ++st.live_count;
        ++st.total_created;
        st.live_bytes += estimated_bytes;
        st.peak_count = std::max(st.peak_count, st.live_count);
        st.peak_bytes = std::max(st.peak_bytes, st.live_bytes);
    } catch (...) {
    }
}

void p6_xcl_profile_release(void* resource) {
    if (!resource) {
        return;
    }
    try {
        auto& state = bridge();
        const std::lock_guard lock(state.profile_mutex);
        const auto ptr = reinterpret_cast<std::uintptr_t>(resource);
        const auto it = state.profile_live.find(ptr);
        if (it == state.profile_live.end()) {
            return;
        }
        auto& st = state.profile_buckets[it->second.key];
        if (st.live_count > 0U) --st.live_count;
        ++st.total_released;
        st.live_bytes = (st.live_bytes >= it->second.bytes) ? (st.live_bytes - it->second.bytes) : 0ULL;
        state.profile_live.erase(it);
    } catch (...) {
    }
}

} // extern "C"

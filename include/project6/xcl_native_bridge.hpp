#pragma once

#include <cstdint>

#if defined(_WIN32)
#if defined(PROJECT6_XCL_BRIDGE_EXPORTS)
#define PROJECT6_XCL_BRIDGE_API __declspec(dllexport)
#else
#define PROJECT6_XCL_BRIDGE_API __declspec(dllimport)
#endif
#else
#define PROJECT6_XCL_BRIDGE_API
#endif

extern "C" {

// Adopts XCL's real PC ID3D12Device* and title DIRECT/COPY ID3D12CommandQueue* objects into
// Project 6's native backend (Device::adopt). When `require_hardware` is non-zero, refuses
// software/WARP adapters instead of falling back. `origin_kind` should be "live_title" for real
// title runs or "authored_fixture" for unit tests.
// Returns 1 on success, 0 on failure.
PROJECT6_XCL_BRIDGE_API int p6_xcl_adopt_device(
    void* d3d12_device, void* direct_queue, void* copy_queue, const char* trace_path,
    const char* title_sha256, const char* run_id, const char* origin_kind, int require_hardware);

// Records a buffer created by the running title (e.g. CreatePlacedResourceX slot 133).
PROJECT6_XCL_BRIDGE_API void p6_xcl_on_buffer_created(
    void* d3d12_device, void* guest_resource, std::uint64_t guest_va, std::uint64_t bytes,
    std::uint64_t caller_rva);

// Called at an engine IASetVertexBuffers / IASetIndexBuffer bind on a real PC command list.
// When `guest_va` matches a live title buffer (and we have not yet selected our first routed
// resource), allocates a real Project 6 native DEFAULT-heap buffer on the adopted device, copies
// the actual bytes from `guest_va`, uploads them on the adopted COPY queue, and writes the native
// D3D12_GPU_VIRTUAL_ADDRESS to `*out_native_gpu_va` so the engine's own command list binds and
// consumes Project 6's native resource directly.
// Returns 1 if `*out_native_gpu_va` was populated, 0 otherwise.
PROJECT6_XCL_BRIDGE_API int p6_xcl_on_ia_buffer_bind(
    void* command_list, std::uint64_t guest_va, std::uint32_t size_bytes,
    std::uint32_t is_index_buffer, std::uint64_t* out_native_gpu_va);

// Called when the title issues DrawInstanced / DrawIndexedInstanced on `command_list`.
PROJECT6_XCL_BRIDGE_API void p6_xcl_on_draw(
    void* command_list, std::uint32_t vertex_or_index_count, std::uint32_t instance_count,
    std::uint32_t indexed, std::uint64_t pso_ptr);

// Called immediately BEFORE XCL forwards ExecuteCommandLists to the real PC DIRECT queue.
// Inserts a real GPU-side DIRECT->COPY wait when any submitted list binds a Project 6 buffer
// whose COPY upload is still in flight.
PROJECT6_XCL_BRIDGE_API void p6_xcl_on_before_execute(
    void* queue, void* const* lists, std::uint32_t list_count);

// Called immediately AFTER XCL forwards ExecuteCommandLists to the real PC DIRECT queue.
// Signals a real DIRECT fence, records bind/draw/submission/last_use events in the shared trace.
PROJECT6_XCL_BRIDGE_API void p6_xcl_on_after_execute(
    void* queue, void* const* lists, std::uint32_t list_count);

// Called when XCL completes a real PresentX on `queue` with `original_hresult`.
// Records the matching `present` event for a Project 6-bound frame and reclaims the native buffer
// only after both COPY and DIRECT fences are observed complete.
PROJECT6_XCL_BRIDGE_API void p6_xcl_on_present(void* queue, std::int32_t original_hresult);

// Waits for any in-flight Project 6 fence, completes deferred reclamation, flushes the trace,
// and releases the adopted Device COM references cleanly.
PROJECT6_XCL_BRIDGE_API void p6_xcl_shutdown();

// Diagnostic query for tests/logging: returns adopted adapter LUID (0 if not adopted).
PROJECT6_XCL_BRIDGE_API std::uint64_t p6_xcl_adopted_luid();

// Diagnostic query: returns 1 once a complete Project 6 buffer + draw + present cycle finished.
PROJECT6_XCL_BRIDGE_API int p6_xcl_has_completed_lifecycle();

// M11: Native BC1/BC7 placed-texture memory management statistics.
struct P6XclTextureStats {
    std::uint64_t routed_total = 0;
    std::uint64_t routed_live = 0;
    std::uint64_t routed_bc1 = 0;
    std::uint64_t routed_bc7 = 0;
    std::uint64_t streaming_tail_created = 0;
    std::uint64_t full_res_created = 0;
    std::uint64_t released_total = 0;
    std::uint64_t pressure_trims = 0;
    std::uint64_t evicted_heads = 0;
    std::uint64_t srv_adjustments = 0;
    std::uint64_t heap_allocated_bytes = 0;
    std::uint64_t heap_reclaimed_bytes = 0;
    std::uint64_t mip_reclaimed_bytes = 0;
    std::uint64_t local_usage_bytes = 0;
    std::uint64_t local_budget_bytes = 0;
    std::uint64_t nonlocal_usage_bytes = 0;
    std::uint64_t nonlocal_budget_bytes = 0;
    std::uint64_t process_private_bytes = 0;
    std::uint64_t peak_local_usage_bytes = 0;
    std::uint64_t peak_process_private_bytes = 0;
    std::uint64_t promoted_total = 0;
    std::uint64_t promoted_denied_pressure = 0;
};

// M11: Attempts to allocate a compatible sampled 2D BC1/BC7 texture (DXGI formats 70/71/72/97/98/99)
// inside Project 6's budget-aware native HeapSuballocator and streaming mip-tail manager.
// Under RTX 3050 4 GB / 16 GB RAM budget pressure, trims LRU allocations, reclaims empty heap
// chunks, and starts large textures on their always-resident <=128x128 mip tail so every texture
// remains genuinely valid and sampleable without exhausting VRAM.
// Returns 1 if Project 6 allocated the resource (writing an AddRef'd ID3D12Resource* to
// `*out_d3d12_resource` and its mip offset to `*out_mip_offset`), or 0 to let XCL handle it.
PROJECT6_XCL_BRIDGE_API int p6_xcl_try_create_placed_texture(
    void* d3d12_device, std::uint64_t guest_va, std::uint32_t width, std::uint32_t height,
    std::uint32_t mip_levels, std::uint32_t dxgi_format, std::uint32_t initial_state,
    std::uint64_t caller_rva, void** out_d3d12_resource, std::uint32_t* out_mip_offset);

// M11: Adjusts SRV mip range for a Project 6-routed texture (touching LRU and shifting
// MostDetailedMip / MipLevels when the texture is resident on its mip tail).
// Returns 1 if `d3d12_resource` is owned by Project 6, 0 otherwise.
PROJECT6_XCL_BRIDGE_API int p6_xcl_on_texture_srv_create(
    void* d3d12_resource, std::uint32_t* inout_most_detailed_mip,
    std::uint32_t* inout_mip_levels);

// M11: Maps an original console subresource index onto a Project 6-routed texture's native
// subresource index (accounting for reduced mip-tail chains and texture arrays).
// Returns:
//   1  if `d3d12_resource` is Project 6-routed and `*out_native_subresource` is resident;
//  -1  if `d3d12_resource` is Project 6-routed and `original_subresource` is an evicted high mip;
//   0  if `d3d12_resource` is not routed by Project 6.
PROJECT6_XCL_BRIDGE_API int p6_xcl_map_texture_subresource(
    void* d3d12_resource, std::uint32_t original_subresource,
    std::uint32_t* out_native_subresource);

// M11: Retires a Project 6-routed texture when the title drops its last COM reference.
// Schedules deferred fence-gated reclamation and reclaims empty heap chunks.
// Returns 1 if `d3d12_resource` was retired by Project 6, 0 otherwise.
PROJECT6_XCL_BRIDGE_API int p6_xcl_on_texture_released(void* d3d12_resource);

// M11: Dynamically promotes a Project 6-routed streaming mip-tail texture to full resolution
// when local VRAM and process commit are within budget. Uploads `mip_bytes` for `target_mip`
// (0-based in the original console mip chain) on the copy queue, swaps the active resource to
// the promoted head (`mip_offset == 0`), and returns an AddRef'd ID3D12Resource* in
// `*out_new_d3d12_resource`. Returns 1 if promoted, 0 if refused (e.g. VRAM pressure or not
// a tail-only routed texture).
PROJECT6_XCL_BRIDGE_API int p6_xcl_try_promote_texture(
    void* d3d12_resource, std::uint32_t target_mip, const void* mip_bytes,
    std::uint64_t mip_byte_size, void** out_new_d3d12_resource, std::uint32_t* out_new_mip_offset);

// M11: Copies current native texture memory management and DXGI/commit stats.
PROJECT6_XCL_BRIDGE_API void p6_xcl_get_texture_stats(P6XclTextureStats* out_stats);

// M11: Captures GetDeviceRemovedReason() and DRED breadcrumbs/page-fault summary into `out_buf`.
PROJECT6_XCL_BRIDGE_API std::uint32_t p6_xcl_capture_dred_diagnostics(
    char* out_buf, std::uint32_t buf_bytes);

// M11: Per-category live allocation profiler (category: 1=gpu_target, 2=sampled_pages,
// 3=sampled_committed, 4=sampled_p6, 5=committed_other, 6=heap_other).
PROJECT6_XCL_BRIDGE_API void p6_xcl_profile_allocation(
    void* resource, std::uint32_t category, std::uint32_t dim, std::uint32_t width,
    std::uint32_t height, std::uint32_t depth_or_array, std::uint32_t mips,
    std::uint32_t dxgi_format, std::uint32_t samples, std::uint32_t flags,
    std::uint64_t estimated_bytes);

PROJECT6_XCL_BRIDGE_API void p6_xcl_profile_release(void* resource);

} // extern "C"

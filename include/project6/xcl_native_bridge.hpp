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

} // extern "C"

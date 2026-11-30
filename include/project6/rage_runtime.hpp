#pragma once

#include <cstdint>

#if !defined(_WIN32)
#define P6_RAGE_RUNTIME_API
#elif defined(PROJECT6_RAGE_RUNTIME_EXPORTS)
#define P6_RAGE_RUNTIME_API __declspec(dllexport)
#else
#define P6_RAGE_RUNTIME_API __declspec(dllimport)
#endif

namespace project6::rage_runtime {

enum class ProbeStatus : std::uint32_t {
    Verified,
    InvalidArgument,
    FileUnavailable,
    WrongBuild,
    InvalidImage,
    BoundaryMismatch,
    LoadedImageMismatch,
    HashUnavailable,
    ImageMappingUnavailable,
    SessionUnavailable,
};

struct ProbeReport {
    std::uint64_t file_bytes;
    std::uint64_t preferred_base;
    std::uint32_t timestamp;
    std::uint32_t image_size;
    std::uint32_t code_entries;
    std::uint32_t renderer_globals;
    std::uint32_t checked_loaded_entries;
    std::uint32_t failed_rva;
    char sha256[65];
};

struct PassiveSession;

enum class DrawProbeStatus : std::uint32_t {
    Observed,
    InvalidArgument,
    UnrecognizedReturnAddress,
    ContextUnavailable,
    InstructionMismatch,
    CommandListMismatch,
    PacketUnavailable,
    PacketShapeMismatch,
    BindingMismatch,
};

enum DrawContextPresence : std::uint32_t {
    HasEffectGroup = 1u << 0,
    HasActivePso = 1u << 1,
    HasCachedPso = 1u << 2,
    HasOpenCommandList = 1u << 3,
    HasPoolRecord = 1u << 4,
};

struct DrawObservation {
    std::uint64_t dirty_mask;
    std::uint32_t call_rva;
    std::uint32_t target_rva;
    std::uint32_t present_fields;
    std::uint32_t requested_shading_rate;
    std::uint32_t cached_shading_rate;
    std::uint8_t requested_topology;
    std::uint8_t cached_topology;
    std::uint8_t tracks_resource_states;
};

struct NonIndexedDrawObservation {
    DrawObservation context;
    std::uint32_t vertex_count;
    std::uint32_t instance_count;
    std::uint32_t first_vertex;
    std::uint32_t first_instance;
};

struct GraphicsRootSrvObservation {
    std::uint64_t guest_gpu_address;
    std::uint32_t root_parameter;
};

enum class RendererProbeStatus : std::uint32_t {
    Observed, InvalidArgument, UnrecognizedInstruction, InstructionMismatch, GlobalsUnavailable, InvalidResult,
};

enum class RendererLifecyclePhase : std::uint8_t { DeviceReturn, SubsystemReturn, ShutdownEntry };
enum class DeviceInitResult : std::uint8_t { NotReported, Failed, Succeeded };

enum RendererSlotPresence : std::uint32_t {
    HasRendererDeviceSlot = 1u << 0,
    HasRendererDirectQueueSlot = 1u << 1,
};

struct RendererLifecycleObservation {
    std::uint32_t instruction_rva;
    std::uint32_t present_slots;
    RendererLifecyclePhase phase;
    DeviceInitResult device_result;
};

enum class BufferProbeStatus : std::uint32_t {
    Accepted,
    InvalidArgument,
    UnrecognizedReturnAddress,
    SnapshotUnavailable,
    InvocationShapeMismatch,
    InvocationPending,
    InvocationMismatch,
    InvocationUnavailable,
};

enum class BufferResult : std::uint8_t {
    Failed,
    BackingOnly,
    ResourceBearing,
};

enum BufferPresence : std::uint32_t {
    HasSuppliedBacking = 1u << 0,
    HasBufferBacking = 1u << 1,
    HasBufferResource = 1u << 2,
    HasBufferGpuAddress = 1u << 3,
    HasBufferCbvHandle = 1u << 4,
};

struct BufferObservation {
    std::uint32_t call_rva;
    std::uint32_t target_rva;
    std::uint32_t element_count;
    std::uint32_t backing_bytes;
    std::uint32_t resource_width;
    std::uint32_t present_fields;
    std::uint16_t element_stride;
    std::uint16_t usage_flags;
    std::uint16_t entry_pool_flags;
    std::uint16_t return_pool_flags;
    BufferResult result;
    std::uint8_t requests_cbv;
    std::uint8_t owns_backing;
};

// Callback-local identities from the same snapshot as a resource-bearing result.
struct BufferBinding {
    std::uint64_t backing;
    std::uint64_t resource;
    std::uint64_t gpu_address;
};

struct BufferRetirement {
    std::uint64_t backing;
    std::uint64_t resource;
    std::uint32_t call_rva;
    std::uint32_t target_rva;
    std::uint16_t usage_flags;
    std::uint16_t pool_flags;
    std::uint8_t requests_cbv;
    std::uint8_t owns_backing;
};

enum class PresentProbeStatus : std::uint32_t {
    Accepted,
    InvalidArgument,
    UnrecognizedReturnAddress,
    SiteUnavailable,
    SnapshotUnavailable,
    InvocationShapeMismatch,
    InvocationPending,
    InvocationMismatch,
    InvocationUnavailable,
};

struct PresentObservation {
    std::uint64_t frame_token;
    std::uint32_t call_rva;
    std::uint32_t plane_count;
    std::uint32_t resource_count;
    std::uint32_t color_space;
    std::uint32_t present_flags;
    std::int32_t original_hresult;
};

// The v1 exports write a report owned by the caller. Call outside loader callbacks.
// File mode reads the exact-build image. Process mode additionally checks the
// mapped main executable. Neither mode installs hooks or creates D3D objects.
extern "C" P6_RAGE_RUNTIME_API ProbeStatus p6_rage_probe_file_v1(
    const wchar_t* path, ProbeReport* report) noexcept;
extern "C" P6_RAGE_RUNTIME_API ProbeStatus p6_rage_probe_mapped_file_v1(
    const wchar_t* path, ProbeReport* report) noexcept;
extern "C" P6_RAGE_RUNTIME_API ProbeStatus p6_rage_probe_current_process_v1(ProbeReport* report) noexcept;

// The authorized cooperative host supplies the title base in this process.
// Keep its image mapped until all callbacks have stopped and the session is closed.
extern "C" P6_RAGE_RUNTIME_API ProbeStatus p6_rage_open_passive_session_v1(
    const wchar_t* path, const void* mapped_title_base, PassiveSession** session, ProbeReport* report) noexcept;
extern "C" P6_RAGE_RUNTIME_API void p6_rage_close_passive_session_v1(PassiveSession* session) noexcept;

// Call synchronously from the owning rendering thread. The host supplies the
// original return address and captured RCX/RDX there. The module reads selected
// fields and reports pointer presence. The observation never changes the context.
extern "C" P6_RAGE_RUNTIME_API DrawProbeStatus p6_rage_observe_draw_v1(
    const PassiveSession* session, const void* original_return_address, const void* render_ctx,
    std::uint64_t dirty_mask, DrawObservation* observation) noexcept;

// Call at the verified indirect DrawInstanced instruction, before dispatch.
// Capture outer RenderCtx in RSI, command list in RCX and the EDX/R8D/R9D
// draw arguments. The original call fixes the fifth argument at zero.
extern "C" P6_RAGE_RUNTIME_API DrawProbeStatus p6_rage_observe_nonindexed_draw_v1(
    const PassiveSession* session, const void* original_instruction, const void* render_ctx,
    const void* command_list, std::uint32_t vertex_count, std::uint32_t instance_count,
    std::uint32_t first_vertex, NonIndexedDrawObservation* observation) noexcept;

// At the verified inline publication instruction, the five packet dwords have
// been written. Capture RSI (RenderCtx), RDI (list) and RAX (next cursor)
// before the title publishes the new cursor. The snapshot is synchronous.
extern "C" P6_RAGE_RUNTIME_API DrawProbeStatus p6_rage_observe_inline_nonindexed_draw_v1(
    const PassiveSession* session, const void* original_instruction, const void* render_ctx,
    const void* command_list, const void* next_cursor, NonIndexedDrawObservation* observation) noexcept;

// Snapshot the first graphics root SRV when its root parameter is zero. At
// the original instruction, capture RSI (context), RDI (list), EDX (base
// parameter), R14D (range index) and R8 (guest GPU address).
extern "C" P6_RAGE_RUNTIME_API DrawProbeStatus p6_rage_observe_first_graphics_root_srv_v1(
    const PassiveSession* session, const void* original_instruction, const void* render_ctx, const void* command_list,
    std::uint32_t base_parameter, std::uint32_t range_index, std::uint64_t guest_gpu_address,
    GraphicsRootSrvObservation* observation) noexcept;

// Snapshot the original device result and slot presence. EAX is meaningful
// only at the checked device initializer return. Nonzero slots can be stale.
extern "C" P6_RAGE_RUNTIME_API RendererProbeStatus p6_rage_observe_renderer_lifecycle_v1(
    const PassiveSession* session, const void* original_instruction, std::uint32_t original_eax,
    RendererLifecycleObservation* observation) noexcept;

// Capture original RCX and RDX before the selected buffer call and capture AL
// at its return, on the same thread and before the caller resumes. Use the
// entry's object pointer at return. One invocation may be pending per thread.
// Cancel a pending invocation if the original call does not return normally.
// Finish or cancel all invocations before closing the session. Failed engine
// calls report entry fields only. Neither callback follows any backing pointer.
extern "C" P6_RAGE_RUNTIME_API BufferProbeStatus p6_rage_begin_buffer_v1(
    const PassiveSession* session, const void* original_return_address, const void* buffer,
    const void* initializer, std::uint64_t* invocation) noexcept;
extern "C" P6_RAGE_RUNTIME_API BufferProbeStatus p6_rage_finish_buffer_v1(
    const PassiveSession* session, const void* original_return_address, const void* buffer,
    std::uint64_t invocation, std::uint8_t original_al, BufferObservation* observation) noexcept;
extern "C" P6_RAGE_RUNTIME_API BufferProbeStatus p6_rage_finish_buffer_with_binding_v1(
    const PassiveSession* session, const void* original_return_address, const void* buffer,
    std::uint64_t invocation, std::uint8_t original_al, BufferObservation* observation, BufferBinding* binding) noexcept;
extern "C" P6_RAGE_RUNTIME_API BufferProbeStatus p6_rage_cancel_buffer_v1(
    const PassiveSession* session, std::uint64_t invocation) noexcept;

// Pass the original RCX before the verified release call and use the same
// object immediately on return, before the caller resumes. Finish or cancel
// on the same thread before closing the session. Recorded addresses are opaque
// identities. Retirement confirms that the object cleared its resource field.
extern "C" P6_RAGE_RUNTIME_API BufferProbeStatus p6_rage_begin_buffer_retirement_v1(
    const PassiveSession* session, const void* original_return_address, const void* buffer,
    std::uint64_t* invocation) noexcept;
extern "C" P6_RAGE_RUNTIME_API BufferProbeStatus p6_rage_finish_buffer_retirement_v1(
    const PassiveSession* session, const void* original_return_address, const void* buffer,
    std::uint64_t invocation, BufferRetirement* retirement) noexcept;
extern "C" P6_RAGE_RUNTIME_API BufferProbeStatus p6_rage_cancel_buffer_retirement_v1(
    const PassiveSession* session, std::uint64_t invocation) noexcept;

// Capture the original RCX, EDX, R8 and R9 at the verified PresentX call.
// The input snapshots and their pointer arrays need to stay readable only until
// begin returns. The observer reads one plane with one resource. It does not
// dereference the queue or resource objects or retain their addresses.
// Finish on the same thread before the caller resumes and supply the original
// EAX as a signed HRESULT. Finish or cancel pending calls before closing the
// session. An accepted observation may contain a failed original HRESULT.
extern "C" P6_RAGE_RUNTIME_API PresentProbeStatus p6_rage_begin_present_v1(
    const PassiveSession* session, const void* original_return_address, const void* queue,
    std::uint32_t plane_count, const void* plane_parameters, const void* present_parameters,
    std::uint64_t* invocation) noexcept;
extern "C" P6_RAGE_RUNTIME_API PresentProbeStatus p6_rage_finish_present_v1(
    const PassiveSession* session, const void* original_return_address, std::uint64_t invocation,
    std::int32_t original_hresult, PresentObservation* observation) noexcept;
extern "C" P6_RAGE_RUNTIME_API PresentProbeStatus p6_rage_cancel_present_v1(
    const PassiveSession* session, std::uint64_t invocation) noexcept;

} // namespace project6::rage_runtime

#undef P6_RAGE_RUNTIME_API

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

} // namespace project6::rage_runtime

#undef P6_RAGE_RUNTIME_API

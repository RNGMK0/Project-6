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

// The v1 exports write a report owned by the caller. Call outside loader callbacks.
// File mode reads the exact-build image. Process mode additionally checks the
// mapped main executable. Neither mode installs hooks or creates D3D objects.
extern "C" P6_RAGE_RUNTIME_API ProbeStatus p6_rage_probe_file_v1(
    const wchar_t* path, ProbeReport* report) noexcept;
extern "C" P6_RAGE_RUNTIME_API ProbeStatus p6_rage_probe_mapped_file_v1(
    const wchar_t* path, ProbeReport* report) noexcept;
extern "C" P6_RAGE_RUNTIME_API ProbeStatus p6_rage_probe_current_process_v1(ProbeReport* report) noexcept;

} // namespace project6::rage_runtime

#undef P6_RAGE_RUNTIME_API

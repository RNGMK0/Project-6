#include "project6/rage_runtime.hpp"

#include <windows.h>

#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

namespace {
using namespace project6::rage_runtime;

void require(bool condition, const char* error) {
    if (!condition) throw std::runtime_error(error);
}

void verify_rejected_hosts(const wchar_t* self) {
    ProbeReport report{};
    PassiveSession* session = nullptr;
    require(p6_rage_open_passive_session_v1(self, GetModuleHandleW(nullptr), &session, &report) ==
                ProbeStatus::WrongBuild && !session,
            "Accepted the unrelated test process as a RAGE session");
    require(p6_rage_open_passive_session_v1(self, nullptr, &session, &report) ==
                ProbeStatus::InvalidArgument && !session,
            "Accepted a missing cooperative image base");
    DrawObservation observation{};
    observation.call_rva = 1;
    require(p6_rage_observe_draw_v1(nullptr, nullptr, nullptr, 0, &observation) == DrawProbeStatus::InvalidArgument &&
                observation.call_rva == 0,
            "An unregistered draw left a stale observation");
}

template <typename T>
void set(std::vector<std::byte>& storage, std::size_t offset, T value) {
    std::memcpy(storage.data() + offset, &value, sizeof(value));
}

void verify_mapped_session(const wchar_t* path) {
    const auto raw = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    require(raw != INVALID_HANDLE_VALUE, "Could not open the local title for read-only observation testing");
    const std::unique_ptr<void, decltype(&CloseHandle)> file(raw, CloseHandle);
    const std::unique_ptr<void, decltype(&CloseHandle)> mapping(
        CreateFileMappingW(file.get(), nullptr, PAGE_READONLY | SEC_IMAGE_NO_EXECUTE, 0, 0, nullptr), CloseHandle);
    require(static_cast<bool>(mapping), "Could not create the non-executing image mapping");
    const std::unique_ptr<void, decltype(&UnmapViewOfFile)> module(
        MapViewOfFile(mapping.get(), FILE_MAP_READ, 0, 0, 0), UnmapViewOfFile);
    require(static_cast<bool>(module), "Could not map the title image");

    ProbeReport report{};
    PassiveSession* session = nullptr;
    const auto open_status = p6_rage_open_passive_session_v1(path, module.get(), &session, &report);
    const std::unique_ptr<PassiveSession, decltype(&p6_rage_close_passive_session_v1)> lease(
        session, p6_rage_close_passive_session_v1);
    require(open_status == ProbeStatus::Verified && session && report.checked_loaded_entries == 20,
            "The pinned mapped image did not open an observation session");

    std::vector<std::byte> context(0x127d8);
    set(context, 0x1220c, std::uint8_t{1});
    set(context, 0x12328, std::uint64_t{1});
    set(context, 0x12330, std::uint64_t{1});
    set(context, 0x1237d, std::uint8_t{3});
    set(context, 0x123fd, std::uint8_t{4});
    set(context, 0x12380, std::uint32_t{0x100});
    set(context, 0x12400, std::uint32_t{0x200});
    set(context, 0x127c8, std::uint64_t{1});
    set(context, 0x127d0, std::uint64_t{1});
    const auto before = context;
    const auto* base = static_cast<const std::byte*>(module.get());
    DrawObservation observation{};
    constexpr std::uint64_t dirty = 0x8000000800000001ull;
    require(p6_rage_observe_draw_v1(session, base + 0x248cf11, context.data(), dirty, &observation) ==
                DrawProbeStatus::Observed,
            "Draw flush observation rejected the verified return address");
    require(observation.dirty_mask == dirty && observation.call_rva == 0x248cf0c &&
                observation.target_rva == 0x32520 &&
                observation.present_fields == (HasEffectGroup | HasActivePso | HasOpenCommandList | HasPoolRecord) &&
                observation.requested_topology == 3 && observation.cached_topology == 4 &&
                observation.requested_shading_rate == 0x100 && observation.cached_shading_rate == 0x200 &&
                observation.tracks_resource_states == 1 && context == before,
            "Draw flush observation lost context state or changed the input");
    require(p6_rage_observe_draw_v1(session, base + 0x248cf3b, context.data(), dirty, &observation) ==
                DrawProbeStatus::Observed && observation.call_rva == 0x248cf36 && observation.target_rva == 0x32130,
            "Root bind observation did not match the verified call site");
    require(p6_rage_observe_draw_v1(session, base + 0x248cf10, context.data(), dirty, &observation) ==
                DrawProbeStatus::UnrecognizedReturnAddress && observation.present_fields == 0,
            "Accepted an unrecognized return address or leaked a previous result");
    const auto* unavailable = reinterpret_cast<const void*>(std::numeric_limits<std::uintptr_t>::max() - 8);
    require(p6_rage_observe_draw_v1(session, base + 0x248cf11, unavailable, dirty, &observation) ==
                DrawProbeStatus::ContextUnavailable && observation.present_fields == 0,
            "Accepted an inaccessible or overflowing context range");
    std::cout << "Verified both exact mapped call sites with authored read-only RenderCtx observations\n";
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc > 2) return 2;
    try {
        verify_rejected_hosts(argv[0]);
        if (argc == 2) verify_mapped_session(argv[1]);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

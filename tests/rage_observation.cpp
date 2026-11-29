#include "project6/rage_runtime.hpp"

#include <windows.h>

#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <thread>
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
    std::uint64_t invocation = 1;
    require(p6_rage_begin_buffer_v1(nullptr, nullptr, nullptr, nullptr, &invocation) ==
                BufferProbeStatus::InvalidArgument && invocation == 0,
            "Accepted a buffer observation without a registered session");
}

template <typename T>
void set(std::vector<std::byte>& storage, std::size_t offset, T value) {
    std::memcpy(storage.data() + offset, &value, sizeof(value));
}

void verify_buffer_observation(const PassiveSession* session, const PassiveSession* other_session,
                               const std::byte* base) {
    constexpr std::uint32_t count = 65537;
    constexpr std::uint16_t stride = 3;
    constexpr std::uint64_t bytes = static_cast<std::uint64_t>(count) * stride;
    std::vector<std::byte> object(0x40);
    std::vector<std::byte> initializer(0x20);
    set(object, 0x08, count);
    set(object, 0x0c, std::uint16_t{0xa003});
    set(object, 0x10, std::uint16_t{0x0201});
    set(object, 0x18, std::uint64_t{1});
    set(initializer, 0x10, std::uint64_t{1});
    set(initializer, 0x18, bytes);
    const auto* return_address = base + 0x4ec5496;
    const auto begin = [&](std::uint64_t& invocation) {
        return p6_rage_begin_buffer_v1(session, return_address, object.data(), initializer.data(), &invocation);
    };
    const auto finish = [&](std::uint64_t invocation, std::uint8_t al, BufferObservation& out) {
        return p6_rage_finish_buffer_v1(session, return_address, object.data(), invocation, al, &out);
    };

    std::uint64_t invocation = 42;
    require(p6_rage_begin_buffer_v1(session, base + 0x4ec54f5, object.data(), initializer.data(), &invocation) ==
                BufferProbeStatus::UnrecognizedReturnAddress && invocation == 0,
            "Accepted the tail thunk as a return address");
    const auto* unavailable = reinterpret_cast<const void*>(std::numeric_limits<std::uintptr_t>::max() - 8);
    require(p6_rage_begin_buffer_v1(session, return_address, object.data(), unavailable, &invocation) ==
                BufferProbeStatus::SnapshotUnavailable && invocation == 0,
            "Read an inaccessible initializer");
    set(initializer, 0x00, std::uint64_t{1});
    require(begin(invocation) == BufferProbeStatus::InvocationShapeMismatch && invocation == 0,
            "Accepted a copy source at a caller that zeroes it");
    set(initializer, 0x00, std::uint64_t{0});
    set(initializer, 0x18, bytes + 1);
    require(begin(invocation) == BufferProbeStatus::InvocationShapeMismatch && invocation == 0,
            "Accepted an initializer with a different byte count");
    set(initializer, 0x18, bytes);
    set(initializer, 0x10, std::uint64_t{2});
    require(begin(invocation) == BufferProbeStatus::InvocationShapeMismatch && invocation == 0,
            "Accepted an initializer that does not refer to the object's entry backing");
    set(initializer, 0x10, std::uint64_t{1});

    const auto entry = object;
    require(begin(invocation) == BufferProbeStatus::Accepted && invocation != 0 && object == entry,
            "Rejected or changed a valid original buffer invocation");
    std::uint64_t duplicate = 1;
    require(begin(duplicate) == BufferProbeStatus::InvocationPending && duplicate == 0,
            "A second begin on the same thread replaced the pending invocation");
    set(initializer, 0x10, std::uint64_t{0}); // RDX's initializer is no longer needed at return.
    set(object, 0x20, std::uint64_t{2});
    set(object, 0x38, std::uint64_t{3});
    const auto returned = object;
    BufferObservation observation{};
    require(p6_rage_finish_buffer_v1(session, return_address, initializer.data(), invocation, 1, &observation) ==
                BufferProbeStatus::InvocationMismatch && observation.call_rva == 0,
            "A different object matched the outstanding invocation");
    require(p6_rage_finish_buffer_v1(other_session, return_address, object.data(), invocation, 1, &observation) ==
                BufferProbeStatus::InvocationMismatch && observation.call_rva == 0,
            "A second session matched the outstanding invocation");
    BufferProbeStatus wrong_thread = BufferProbeStatus::Accepted;
    std::thread alternate([&] {
        BufferObservation unrelated{};
        wrong_thread = finish(invocation, 1, unrelated);
    });
    alternate.join();
    require(wrong_thread == BufferProbeStatus::InvocationMismatch,
            "A different thread consumed the outstanding invocation");
    require(finish(invocation, 1, observation) == BufferProbeStatus::Accepted &&
                observation.call_rva == 0x4ec5491 && observation.target_rva == 0x6dc20 &&
                observation.result == BufferResult::ResourceBearing && observation.element_count == count &&
                observation.element_stride == stride && observation.backing_bytes == bytes &&
                observation.resource_width == bytes && observation.entry_pool_flags == 0x0201 &&
                observation.return_pool_flags == 0x0201 && observation.owns_backing == 0 &&
                observation.requests_cbv == 0 && observation.usage_flags == 0 &&
                observation.present_fields == (HasSuppliedBacking | HasBufferBacking | HasBufferResource |
                                               HasBufferGpuAddress) && object == returned,
            "Lost or changed the successful buffer fields");
    require(finish(invocation, 1, observation) == BufferProbeStatus::InvocationMismatch &&
                observation.present_fields == 0,
            "Consumed a completed invocation twice or left stale metadata");

    set(object, 0x18, std::uint64_t{0});
    set(object, 0x0e, std::uint16_t{4});
    require(begin(invocation) == BufferProbeStatus::Accepted, "Rejected an invocation without supplied backing");
    set(object, 0x10, std::uint16_t{0x0205});
    set(object, 0x18, std::uint64_t{1});
    set(object, 0x20, std::uint64_t{0});
    require(finish(invocation, 1, observation) == BufferProbeStatus::Accepted &&
                observation.result == BufferResult::BackingOnly && observation.owns_backing == 1 &&
                observation.requests_cbv == 1 && observation.usage_flags == 4 &&
                observation.entry_pool_flags == 0x0201 && observation.return_pool_flags == 0x0205 &&
                observation.present_fields == (HasBufferBacking | HasBufferCbvHandle) &&
                observation.backing_bytes == bytes && observation.resource_width == ((bytes + 15) & ~std::uint64_t{15}),
            "Confused an owned backing-only result or its CBV handle with a resource or GPU address");

    set(initializer, 0x10, std::uint64_t{1});
    require(begin(invocation) == BufferProbeStatus::Accepted, "Could not begin an observed failure");
    set(object, 0x08, std::uint32_t{1});
    set(object, 0x20, std::uint64_t{2});
    require(finish(invocation, 0, observation) == BufferProbeStatus::Accepted &&
                observation.result == BufferResult::Failed && observation.element_count == count &&
                observation.return_pool_flags == 0 && observation.owns_backing == 0 &&
                observation.present_fields == HasSuppliedBacking,
            "Interpreted stale object data as output of a failed call");
    set(object, 0x08, count);
    require(begin(invocation) == BufferProbeStatus::Accepted &&
                finish(invocation, 2, observation) == BufferProbeStatus::InvocationShapeMismatch &&
                observation.call_rva == 0,
            "Accepted a noncanonical AL result");
    require(begin(invocation) == BufferProbeStatus::Accepted, "Could not begin a return mismatch test");
    set(object, 0x18, std::uint64_t{2});
    require(finish(invocation, 1, observation) == BufferProbeStatus::InvocationShapeMismatch &&
                observation.call_rva == 0 && finish(invocation, 1, observation) == BufferProbeStatus::InvocationMismatch,
            "An inconsistent successful result produced or retained a resource observation");
    set(object, 0x18, std::uint64_t{1});
    require(begin(invocation) == BufferProbeStatus::Accepted, "Could not begin an invocation for cancellation");
    require(p6_rage_cancel_buffer_v1(session, invocation) == BufferProbeStatus::Accepted &&
                finish(invocation, 1, observation) == BufferProbeStatus::InvocationMismatch,
            "Cancellation left a consumable pending invocation");
    set(object, 0x08, std::numeric_limits<std::uint32_t>::max());
    set(object, 0x0c, std::uint16_t{1});
    set(initializer, 0x18, static_cast<std::uint64_t>(std::numeric_limits<std::uint32_t>::max()));
    require(begin(invocation) == BufferProbeStatus::InvocationShapeMismatch && invocation == 0,
            "Accepted a resource width that overflows when aligned");
    std::cout << "Verified paired grcBuffer observations with authored metadata\n";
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
    PassiveSession* other_session = nullptr;
    const auto other_status = p6_rage_open_passive_session_v1(path, module.get(), &other_session, &report);
    const std::unique_ptr<PassiveSession, decltype(&p6_rage_close_passive_session_v1)> other_lease(
        other_session, p6_rage_close_passive_session_v1);
    require(other_status == ProbeStatus::Verified && other_session, "Cannot open a second passive observation session");
    verify_buffer_observation(session, other_session, base);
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

#include "project6/rage_runtime.hpp"

#include <windows.h>

#include <array>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

void verify_buffer_routing(const project6::rage_runtime::PassiveSession& session, const std::byte* image);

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
    invocation = 1;
    require(p6_rage_begin_buffer_retirement_v1(nullptr, nullptr, nullptr, &invocation) ==
                BufferProbeStatus::InvalidArgument && invocation == 0,
            "Accepted a buffer retirement without a registered session");
    invocation = 1;
    require(p6_rage_begin_present_v1(nullptr, nullptr, nullptr, 1, nullptr, nullptr, &invocation) ==
                PresentProbeStatus::InvalidArgument && invocation == 0,
            "Accepted a present observation without a registered session");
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
    const auto finish_with_binding = [&](std::uint64_t invocation, std::uint8_t al, BufferObservation& out,
                                         BufferBinding& binding) {
        return p6_rage_finish_buffer_with_binding_v1(session, return_address, object.data(), invocation, al,
                                                     &out, &binding);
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
    require(p6_rage_finish_buffer_with_binding_v1(session, return_address, object.data(), invocation, 1,
                                                 &observation, nullptr) == BufferProbeStatus::InvalidArgument,
            "Accepted a missing binding output");
    BufferBinding binding{};
    require(finish_with_binding(invocation, 1, observation, binding) == BufferProbeStatus::Accepted &&
                observation.call_rva == 0x4ec5491 && observation.target_rva == 0x6dc20 &&
                observation.result == BufferResult::ResourceBearing && observation.element_count == count &&
                observation.element_stride == stride && observation.backing_bytes == bytes &&
                observation.resource_width == bytes && observation.entry_pool_flags == 0x0201 &&
                observation.return_pool_flags == 0x0201 && observation.owns_backing == 0 &&
                observation.requests_cbv == 0 && observation.usage_flags == 0 &&
                observation.present_fields == (HasSuppliedBacking | HasBufferBacking | HasBufferResource |
                                               HasBufferGpuAddress) && object == returned &&
                binding.backing == 1 && binding.resource == 2 && binding.gpu_address == 3,
            "Lost or changed the successful buffer fields");
    require(finish_with_binding(invocation, 1, observation, binding) == BufferProbeStatus::InvocationMismatch &&
                observation.present_fields == 0 && binding.backing == 0 && binding.resource == 0 &&
                binding.gpu_address == 0,
            "Consumed a completed invocation twice or left stale metadata");

    set(object, 0x18, std::uint64_t{0});
    set(object, 0x0e, std::uint16_t{4});
    require(begin(invocation) == BufferProbeStatus::Accepted, "Rejected an invocation without supplied backing");
    set(object, 0x10, std::uint16_t{0x0205});
    set(object, 0x18, std::uint64_t{1});
    set(object, 0x20, std::uint64_t{0});
    binding = {1, 2, 3};
    require(finish_with_binding(invocation, 1, observation, binding) == BufferProbeStatus::Accepted &&
                observation.result == BufferResult::BackingOnly && observation.owns_backing == 1 &&
                observation.requests_cbv == 1 && observation.usage_flags == 4 &&
                observation.entry_pool_flags == 0x0201 && observation.return_pool_flags == 0x0205 &&
                observation.present_fields == (HasBufferBacking | HasBufferCbvHandle) &&
                observation.backing_bytes == bytes && observation.resource_width == ((bytes + 15) & ~std::uint64_t{15}) &&
                binding.backing == 0 && binding.resource == 0 && binding.gpu_address == 0,
            "Confused an owned backing-only result or its CBV handle with a resource or GPU address");

    set(initializer, 0x10, std::uint64_t{1});
    require(begin(invocation) == BufferProbeStatus::Accepted, "Could not begin a resource-bearing CBV invocation");
    set(object, 0x20, std::uint64_t{2});
    require(finish_with_binding(invocation, 1, observation, binding) == BufferProbeStatus::Accepted &&
                observation.result == BufferResult::ResourceBearing && (observation.present_fields & HasBufferCbvHandle) &&
                binding.backing == 1 && binding.resource == 2 && binding.gpu_address == 0,
            "An opaque CBV handle escaped as a GPU address");

    require(begin(invocation) == BufferProbeStatus::Accepted, "Could not begin an observed failure");
    set(object, 0x08, std::uint32_t{1});
    require(finish_with_binding(invocation, 0, observation, binding) == BufferProbeStatus::Accepted &&
                observation.result == BufferResult::Failed && observation.element_count == count &&
                observation.return_pool_flags == 0 && observation.owns_backing == 0 &&
                observation.present_fields == HasSuppliedBacking && binding.backing == 0 && binding.resource == 0 &&
                binding.gpu_address == 0,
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

void verify_buffer_retirement(const PassiveSession* session, const PassiveSession* other_session,
                               const std::byte* base) {
    std::vector<std::byte> object(0x28);
    const auto* return_address = base + 0x4fafd84;
    const auto begin = [&](std::uint64_t& invocation) {
        return p6_rage_begin_buffer_retirement_v1(session, return_address, object.data(), &invocation);
    };
    const auto finish = [&](std::uint64_t invocation, BufferRetirement& out) {
        return p6_rage_finish_buffer_retirement_v1(session, return_address, object.data(), invocation, &out);
    };
    std::uint64_t invocation = 42;
    require(p6_rage_begin_buffer_retirement_v1(session, base + 0x4fafda5, object.data(), &invocation) ==
                BufferProbeStatus::UnrecognizedReturnAddress && invocation == 0,
            "Accepted a retirement thunk as an original return address");
    const auto* unavailable = reinterpret_cast<const void*>(std::numeric_limits<std::uintptr_t>::max() - 8);
    require(p6_rage_begin_buffer_retirement_v1(session, return_address, unavailable, &invocation) ==
                BufferProbeStatus::SnapshotUnavailable && invocation == 0,
            "Read an unavailable retirement object");
    require(begin(invocation) == BufferProbeStatus::InvocationShapeMismatch && invocation == 0,
            "Accepted a retirement without a resource identity");

    set(object, 0x18, std::uint64_t{1});
    set(object, 0x20, std::uint64_t{2});
    require(begin(invocation) == BufferProbeStatus::Accepted && invocation != 0,
            "Rejected resource retirement at the exact original return");
    std::uint64_t duplicate = 1;
    require(begin(duplicate) == BufferProbeStatus::InvocationPending && duplicate == 0,
            "A reentrant retirement began on the same thread");
    BufferRetirement retirement{};
    require(p6_rage_finish_buffer_retirement_v1(session, base + 0x2496d47, object.data(), invocation, &retirement) ==
                BufferProbeStatus::InvocationMismatch && retirement.resource == 0,
            "A different verified return matched the pending retirement");
    require(p6_rage_finish_buffer_retirement_v1(session, return_address, unavailable, invocation, &retirement) ==
                BufferProbeStatus::InvocationMismatch && retirement.resource == 0,
            "A different object matched the pending retirement");
    require(p6_rage_finish_buffer_retirement_v1(other_session, return_address, object.data(), invocation, &retirement) ==
                BufferProbeStatus::InvocationMismatch && retirement.resource == 0,
            "A different session matched the pending retirement");
    BufferProbeStatus wrong_thread = BufferProbeStatus::Accepted;
    std::thread alternate([&] {
        BufferRetirement unrelated{};
        wrong_thread = finish(invocation, unrelated);
    });
    alternate.join();
    require(wrong_thread == BufferProbeStatus::InvocationMismatch,
            "A different thread consumed the pending retirement");
    require(finish(invocation, retirement) == BufferProbeStatus::InvocationShapeMismatch && retirement.resource == 0 &&
                finish(invocation, retirement) == BufferProbeStatus::InvocationMismatch,
            "A retirement that left its resource live produced a report or retained the token");
    require(begin(invocation) == BufferProbeStatus::Accepted &&
                p6_rage_cancel_buffer_retirement_v1(session, invocation) == BufferProbeStatus::Accepted &&
                finish(invocation, retirement) == BufferProbeStatus::InvocationMismatch,
            "Cancellation left a consumable retirement");

    for (const std::uint32_t call : {0x1b4da37u, 0x24736e8u, 0x2496d42u, 0x4fafd7fu}) {
        set(object, 0x0e, std::uint16_t{4});
        set(object, 0x10, std::uint16_t{0x0205});
        set(object, 0x18, std::uint64_t{1});
        set(object, 0x20, std::uint64_t{2});
        const auto entry = object;
        const auto* verified_return = base + call + 5;
        require(p6_rage_begin_buffer_retirement_v1(session, verified_return, object.data(), &invocation) ==
                    BufferProbeStatus::Accepted && object == entry,
                "A verified retirement CALL was rejected or changed its object");
        set(object, 0x18, std::uint64_t{0});
        set(object, 0x20, std::uint64_t{0});
        const auto returned = object;
        require(p6_rage_finish_buffer_retirement_v1(session, verified_return, object.data(), invocation, &retirement) ==
                    BufferProbeStatus::Accepted && retirement.call_rva == call && retirement.target_rva == 0x4fafdb0 &&
                    retirement.backing == 1 && retirement.resource == 2 && retirement.usage_flags == 4 &&
                    retirement.pool_flags == 0x0205 && retirement.requests_cbv == 1 && retirement.owns_backing == 1 &&
                    object == returned,
                "Lost the pre-call retirement identities or changed the returned object");
    }
    std::cout << "Verified four paired grcBuffer retirement sites with authored metadata\n";
}

void verify_present_observation(const PassiveSession* session, const PassiveSession* other_session,
                                const std::byte* base) {
    const auto* return_address = base + 0x24824c7;
    constexpr std::uint64_t frame = 0x123456789abcdef0ull;
    constexpr std::int32_t failure = -1;
    const std::uint64_t queue = 0; // Identity only. The observer does not dereference it.
    std::uint64_t resource = 1; // A non-null marker. The resource object is never read.
    const auto resources = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(&resource));
    const auto unavailable = std::numeric_limits<std::uintptr_t>::max() - 4;
    std::vector<std::byte> plane(0x48);
    std::vector<std::byte> params(0x20);
    set(plane, 0x00, frame);
    set(plane, 0x08, std::uint32_t{1});
    set(plane, 0x10, resources);
    set(plane, 0x28, std::uint32_t{3});
    set(params, 0x18, std::uint32_t{1});
    const auto begin = [&](std::uint64_t& token, std::uint32_t planes = 1) {
        return p6_rage_begin_present_v1(session, return_address, &queue, planes, plane.data(), params.data(), &token);
    };
    const auto finish = [&](std::uint64_t token, std::int32_t result, PresentObservation& output) {
        return p6_rage_finish_present_v1(session, return_address, token, result, &output);
    };

    std::uint64_t invocation = 1;
    require(p6_rage_begin_present_v1(session, return_address - 1, &queue, 1, plane.data(), params.data(),
                                     &invocation) == PresentProbeStatus::UnrecognizedReturnAddress && invocation == 0,
            "Accepted an unrelated present return address");
    require(begin(invocation, 0) == PresentProbeStatus::InvocationShapeMismatch && invocation == 0 &&
                begin(invocation, 2) == PresentProbeStatus::InvocationShapeMismatch && invocation == 0,
            "Accepted a null-display or multi-plane call in the single-plane observer");
    set(plane, 0x08, std::uint32_t{2});
    require(begin(invocation) == PresentProbeStatus::InvocationShapeMismatch && invocation == 0,
            "Accepted a multi-resource present plane");
    set(plane, 0x08, std::uint32_t{1});
    set(plane, 0x10, static_cast<std::uint64_t>(unavailable));
    require(begin(invocation) == PresentProbeStatus::SnapshotUnavailable && invocation == 0,
            "Accepted an inaccessible present resources array");
    set(plane, 0x10, resources);
    resource = 0;
    require(begin(invocation) == PresentProbeStatus::InvocationShapeMismatch && invocation == 0,
            "Accepted a null resource");
    resource = 1;
    set(params, 0x18, std::uint32_t{2});
    require(begin(invocation) == PresentProbeStatus::InvocationShapeMismatch && invocation == 0,
            "Accepted a present option outside the build-locked caller's range");
    set(params, 0x18, std::uint32_t{1});

    const auto before_plane = plane;
    const auto before_params = params;
    require(begin(invocation) == PresentProbeStatus::Accepted && invocation != 0 &&
                plane == before_plane && params == before_params && resource == 1,
            "Rejected or changed a valid entry snapshot");
    std::uint64_t duplicate = 1;
    require(begin(duplicate) == PresentProbeStatus::InvocationPending && duplicate == 0,
            "Replaced a pending present observation");

    PresentObservation observation{};
    observation.frame_token = 1;
    require(p6_rage_finish_present_v1(other_session, return_address, invocation, failure, &observation) ==
                PresentProbeStatus::InvocationMismatch && observation.frame_token == 0,
            "A different session consumed a pending present");
    PresentProbeStatus alternate = PresentProbeStatus::Accepted;
    std::thread other_thread([&] {
        PresentObservation output{};
        alternate = finish(invocation, failure, output);
    });
    other_thread.join();
    require(alternate == PresentProbeStatus::InvocationMismatch,
            "A different thread consumed a pending present");
    require(p6_rage_finish_present_v1(session, return_address - 1, invocation, failure, &observation) ==
                PresentProbeStatus::UnrecognizedReturnAddress && observation.frame_token == 0,
            "A different return site consumed a pending present");

    set(plane, 0x00, std::uint64_t{0});
    set(plane, 0x10, std::uint64_t{0});
    set(params, 0x18, std::uint32_t{0});
    require(finish(invocation, failure, observation) == PresentProbeStatus::Accepted &&
                observation.call_rva == 0x24824c1 && observation.frame_token == frame &&
                observation.plane_count == 1 && observation.resource_count == 1 &&
                observation.color_space == 3 && observation.present_flags == 1 &&
                observation.original_hresult == failure,
            "Failed HRESULT or entry metadata changed at return");
    require(finish(invocation, 0, observation) == PresentProbeStatus::InvocationMismatch && observation.call_rva == 0,
            "Consumed the present return twice or left stale output");

    plane = before_plane;
    params = before_params;
    require(begin(invocation) == PresentProbeStatus::Accepted &&
                p6_rage_cancel_present_v1(session, invocation) == PresentProbeStatus::Accepted &&
                finish(invocation, 0, observation) == PresentProbeStatus::InvocationMismatch,
            "Cancelling a present left a consumable invocation");
    require(begin(invocation) == PresentProbeStatus::Accepted, "Could not begin a code authentication test");
    // Protect only the test's non-executing view. The file is opened read-only.
    auto* call_address = const_cast<std::byte*>(base) + 0x24824c1;
    DWORD original_protection = 0;
    require(VirtualProtect(call_address, 1, PAGE_NOACCESS, &original_protection) != 0,
            "Could not make the test instruction unreadable");
    const auto unavailable_status = finish(invocation, 0, observation);
    DWORD unused = 0;
    const auto restored = VirtualProtect(call_address, 1, original_protection, &unused);
    require(restored != 0 && unavailable_status == PresentProbeStatus::SiteUnavailable && observation.call_rva == 0 &&
                finish(invocation, 0, observation) == PresentProbeStatus::InvocationMismatch,
            "An unreadable call site produced or retained a present observation");
    require(begin(invocation) == PresentProbeStatus::Accepted &&
                finish(invocation, 0, observation) == PresentProbeStatus::Accepted &&
                observation.original_hresult == 0,
            "Could not observe a successful present after restoring the view");
    std::cout << "Verified paired PresentX observations with authored single-plane metadata\n";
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
    require(open_status == ProbeStatus::Verified && session && report.checked_loaded_entries == 22 &&
                report.renderer_globals == 9,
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
    NonIndexedDrawObservation recorded{};
    constexpr std::uint32_t vertex_count = 3;
    constexpr std::uint32_t first_vertex = 17;
    const auto* verified_list = reinterpret_cast<const void*>(1);
    const auto* wrong_list = reinterpret_cast<const void*>(2);
    require(p6_rage_observe_nonindexed_draw_v1(session, base + 0x0bff03, context.data(), verified_list,
                vertex_count, 1, first_vertex, &recorded) == DrawProbeStatus::Observed &&
                recorded.context.call_rva == 0x0bff03 && (recorded.context.present_fields & HasOpenCommandList) != 0 &&
                recorded.vertex_count == vertex_count && recorded.instance_count == 1 &&
                recorded.first_vertex == first_vertex && recorded.first_instance == 0 && context == before,
            "Lost the exact nonindexed arguments or changed the original context");
    require(p6_rage_observe_nonindexed_draw_v1(session, base + 0x0bff03, context.data(), wrong_list,
                vertex_count, 1, first_vertex, &recorded) == DrawProbeStatus::CommandListMismatch &&
                recorded.vertex_count == 0,
            "Accepted a command list from another context");
    require(p6_rage_observe_nonindexed_draw_v1(session, base + 0x0bff06, context.data(), verified_list,
                vertex_count, 1, first_vertex, &recorded) == DrawProbeStatus::UnrecognizedReturnAddress,
            "Confused the nonindexed call instruction with its return site");
    std::cout << "Verified the mapped nonindexed draw dispatch and authored arguments\n";
    std::vector<std::byte> inline_list(0x30);
    std::array<std::uint32_t, 5> inline_packet{0x4003c300, 2, vertex_count, first_vertex, 0};
    const auto cursor = reinterpret_cast<std::uintptr_t>(inline_packet.data());
    const auto* next_cursor = reinterpret_cast<const std::byte*>(inline_packet.data()) + sizeof(inline_packet);
    const auto next = reinterpret_cast<std::uintptr_t>(next_cursor);
    set(inline_list, 0x18, static_cast<std::uint64_t>(cursor));
    set(inline_list, 0x28, static_cast<std::uint64_t>(next));
    set(context, 0x127c8, static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(inline_list.data())));
    const auto* publish = base + 0x0bffb2;
    const auto observe_inline = [&](const void* advance) {
        return p6_rage_observe_inline_nonindexed_draw_v1(session, publish, context.data(), inline_list.data(),
                                                        advance, &recorded);
    };
    require(observe_inline(next_cursor) == DrawProbeStatus::Observed && recorded.context.call_rva == 0x0bffb2 &&
                recorded.vertex_count == vertex_count && recorded.instance_count == 2 &&
                recorded.first_vertex == first_vertex && recorded.first_instance == 0,
            "Did not decode the authored nonindexed packet in original order");
    inline_packet[0] = 0x4003e600;
    require(observe_inline(next_cursor) == DrawProbeStatus::Observed &&
                observe_inline(next_cursor - 4) == DrawProbeStatus::PacketShapeMismatch,
            "Rejected the second packet header or accepted the wrong cursor advance");
    inline_packet[4] = 1;
    require(observe_inline(next_cursor) == DrawProbeStatus::PacketShapeMismatch && recorded.instance_count == 0,
            "Accepted inconsistent inline start instance");
    std::cout << "Verified the mapped inline draw publication with authored packet fields\n";
    RendererLifecycleObservation lifecycle{};
    const auto lifecycle_at = [&](std::size_t rva, std::uint32_t eax) {
        return p6_rage_observe_renderer_lifecycle_v1(session, base + rva, eax, &lifecycle);
    };
    require(lifecycle_at(0x19f4f54, 1) == RendererProbeStatus::Observed &&
                lifecycle.phase == RendererLifecyclePhase::DeviceReturn &&
                lifecycle.device_result == DeviceInitResult::Succeeded && lifecycle.present_slots == 0,
            "Invented initialized slot contents in the exact non-executing image");
    require(lifecycle_at(0x19f4f54, 0) == RendererProbeStatus::Observed &&
                lifecycle.device_result == DeviceInitResult::Failed &&
                lifecycle_at(0x19f4f54, 2) == RendererProbeStatus::InvalidResult && lifecycle.instruction_rva == 0,
            "Misclassified the checked device initializer result");
    require(lifecycle_at(0x580437e, 18) == RendererProbeStatus::Observed &&
                lifecycle.phase == RendererLifecyclePhase::SubsystemReturn &&
                lifecycle.device_result == DeviceInitResult::NotReported,
            "Interpreted an unchecked subsystem result as a Boolean");
    require(lifecycle_at(0x22468c0, 1) == RendererProbeStatus::Observed &&
                lifecycle.phase == RendererLifecyclePhase::ShutdownEntry &&
                lifecycle.device_result == DeviceInitResult::NotReported &&
                lifecycle_at(0x2497b12, 1) == RendererProbeStatus::UnrecognizedInstruction,
            "Misclassified shutdown or accepted the physical continuation of a tail jump");
    std::cout << "Verified mapped renderer lifecycle sites with authored original register values\n";
    PassiveSession* other_session = nullptr;
    const auto other_status = p6_rage_open_passive_session_v1(path, module.get(), &other_session, &report);
    const std::unique_ptr<PassiveSession, decltype(&p6_rage_close_passive_session_v1)> other_lease(
        other_session, p6_rage_close_passive_session_v1);
    require(other_status == ProbeStatus::Verified && other_session, "Cannot open a second passive observation session");
    verify_buffer_observation(session, other_session, base);
    verify_buffer_retirement(session, other_session, base);
    verify_buffer_routing(*session, base);
    verify_present_observation(session, other_session, base);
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

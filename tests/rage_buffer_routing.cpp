#include "project6/rage_buffer_routing.hpp"

#include <array>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {

using namespace project6::rage_runtime;
using namespace project6::scarlett_abi;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template<typename T, std::size_t N>
void set(std::array<std::byte, N>& storage, std::size_t offset, T value) {
    std::memcpy(storage.data() + offset, &value, sizeof(value));
}

} // namespace

void verify_buffer_routing(const project6::rage_runtime::PassiveSession& session, const std::byte* image) {
    project6::rhi::Device device(project6::rhi::Adapter::Warp);
    AdapterActivationOptions options;
    options.opt_in_enabled = true;
    options.build_identity = {ScarlettBuildConstants::kTimeDateStamp, ScarlettBuildConstants::kImageBase,
        ScarlettBuildConstants::kImageSize, std::string(ScarlettBuildConstants::kSha256)};
    ScarlettRhiBridge bridge(device, options);
    BufferRouting routing(session, bridge);

    std::array<std::byte, 0x40> object{};
    std::array<std::byte, 0x20> initializer{};
    std::array<std::byte, 64> backing{};
    for (std::size_t i = 0; i < backing.size(); ++i) backing[i] = std::byte{static_cast<unsigned char>(i ^ 0x9d)};
    const GuestCpuAddress guest_cpu{reinterpret_cast<std::uintptr_t>(backing.data())};
    constexpr GuestGpuAddress guest_gpu{0x2000000040ull};
    constexpr std::uint64_t original_resource = 0x31415926;
    const auto object_identity = reinterpret_cast<std::uintptr_t>(object.data());
    set(object, 0x08, std::uint32_t{16});
    set(object, 0x0c, std::uint16_t{4});
    set(object, 0x18, guest_cpu.value);
    set(initializer, 0x10, guest_cpu.value);
    set(initializer, 0x18, static_cast<std::uint64_t>(backing.size()));

    const auto* create_return = image + 0x4ec5496;
    const auto* release_return = image + 0x2496d47;
    const auto finish_creation = [&](std::uint8_t original_al, std::uint64_t resource, BufferBackingSnapshot snapshot) {
        std::uint64_t invocation = 0;
        require(p6_rage_begin_buffer_v1(&session, create_return, object.data(), initializer.data(), &invocation) ==
            BufferProbeStatus::Accepted, "Could not start the paired observed creation");
        set(object, 0x20, resource);
        set(object, 0x38, guest_gpu.value);
        const auto original_result = object;
        const auto id = routing.finish_creation(create_return, object.data(), invocation, original_al, snapshot);
        require(object == original_result, "Native route modified the original object");
        return id;
    };

    const BufferBackingSnapshot snapshot{guest_cpu, backing};
    require(!finish_creation(0, original_resource, snapshot) && !finish_creation(1, 0, snapshot),
            "Paired failed or backing-only creation");
    require(!finish_creation(1, original_resource, {GuestCpuAddress{guest_cpu.value + 1}, backing}) &&
            !finish_creation(1, original_resource, {guest_cpu, std::span(backing).first(63)}),
            "Paired an unauthenticated backing address or a truncated payload");
    set(object, 0x0e, std::uint16_t{4});
    require(!finish_creation(1, original_resource, snapshot), "Paired a CBV path as a plain buffer");
    set(object, 0x0e, std::uint16_t{0});

    const auto first = finish_creation(1, original_resource, snapshot);
    require(first && bridge.find_observed_buffer(object_identity) == first && bridge.find_by_guest_gpu(guest_gpu) == first,
            "Did not pair the verified lifetime with the native bridge");
    require(bridge.readback_buffer(*first, 0, backing.size()) == std::vector<std::byte>(backing.begin(), backing.end()),
            "Native WARP readback changed the observed backing bytes");
    std::array<std::byte, 0x127d8> context{};
    constexpr std::uint64_t list_identity = 0x4444;
    const auto* list = reinterpret_cast<const void*>(list_identity);
    set(context, 0xda40, guest_gpu.value);
    set(context, 0x127c8, list_identity);
    GraphicsRootSrvObservation root{};
    const auto* root_site = image + 0x03230e;
    require(p6_rage_observe_first_graphics_root_srv_v1(&session, root_site, context.data(), list, 0, 0,
                guest_gpu.value, &root) == DrawProbeStatus::Observed && root.root_parameter == 0 &&
                bridge.find_by_guest_gpu(GuestGpuAddress{root.guest_gpu_address}) == first,
            "The original root SRV binding did not resolve to its routed native buffer");
    require(p6_rage_observe_first_graphics_root_srv_v1(&session, root_site, context.data(), list, 1, 0,
                guest_gpu.value, &root) == DrawProbeStatus::BindingMismatch && root.guest_gpu_address == 0 &&
            p6_rage_observe_first_graphics_root_srv_v1(&session, root_site, context.data(), list, 0, 0,
                guest_gpu.value + 4, &root) == DrawProbeStatus::BindingMismatch,
            "Allowed a different root parameter or unverified guest GPU address");
    require(!finish_creation(1, original_resource, snapshot), "Replaced a still-routed original lifetime");
    require(!routing.begin_retirement(image + 0x2496d48, object.data()), "Paired an unverified release call site");

    const auto uncleared = routing.begin_retirement(release_return, object.data());
    require(uncleared && !routing.finish_retirement(release_return, object.data(), *uncleared, 7) &&
            bridge.find_observed_buffer(object_identity) == first,
            "Retired the native buffer before the original resource was cleared");
    const auto release = routing.begin_retirement(release_return, object.data());
    require(release.has_value(), "Could not begin the observed release-and-reinitialize path");
    set(object, 0x20, std::uint64_t{0});
    require(routing.finish_retirement(release_return, object.data(), *release, 7) &&
            !bridge.find_observed_buffer(object_identity) && bridge.retire_completed_fences(6) == 0,
            "Did not schedule the verified original release on the supplied retirement gate");

    const auto second = finish_creation(1, original_resource, snapshot);
    require(second && second != first && !routing.finish_retirement(release_return, object.data(), *release, 7) &&
            bridge.retire_completed_fences(7) == 1 && bridge.find_observed_buffer(object_identity) == second,
            "A stale release affected a reused original object, resource, or address");
    const auto final_release = routing.begin_retirement(release_return, object.data());
    require(final_release.has_value(), "Could not begin the second observed release");
    set(object, 0x20, std::uint64_t{0});
    require(routing.finish_retirement(release_return, object.data(), *final_release, 8) &&
            bridge.retire_completed_fences(8) == 1 && !bridge.find_by_guest_gpu(guest_gpu),
            "The second observed release did not clear the guest GPU lookup");
    std::cout << "WARP verified authored grcBuffer routing, root SRV identity and address reuse\n";
}

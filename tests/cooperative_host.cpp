// Authored WARP regression for the cooperative host path.
//
// The fixture creates one game-shaped grcBuffer through the same native
// creation path the live detours use, then issues the real root-SRV bind and
// DIRECT submission that the live host performs at the verified graphics
// root-SRV call. The trace must complete the buffer lifecycle. The frame
// lifecycle stays incomplete because this fixture has no game draw or present.

#include "project6/cooperative_host.hpp"
#include "project6/rage_buffer_routing.hpp"
#include "project6/renderer_trace_recorder.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace project6;
using namespace project6::rage_runtime;
using namespace project6::scarlett_abi;
using namespace project6::cooperative;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

} // namespace

int main(int argc, char** argv) {
    const std::string trace_path = argc > 1 ? argv[1] : "renderer-trace-cooperative.jsonl";
    auto adapter = project6::rhi::Adapter::Warp;
    bool validate = false;
    bool check_non_common = false;
    bool check_foreign = false;
    bool check_release_before_bind = false;
    for (int i = 2; i < argc; ++i) {
        const std::string_view option(argv[i]);
        if (option == "--hardware") adapter = project6::rhi::Adapter::Hardware;
        else if (option == "--validate") validate = true;
        else if (option == "--check-non-common") check_non_common = true;
        else if (option == "--check-foreign") check_foreign = true;
        else if (option == "--check-release-before-bind") check_release_before_bind = true;
        else return 2;
    }
    try {
        if (validate) project6::rhi::Device::enable_gpu_validation();
        project6::rhi::Device device(adapter);

        if (check_foreign) {
            project6::rhi::Device owner(adapter);
            auto buffer = owner.create_buffer(4096);
            try {
                (void)device.bind_buffer_srv(buffer);
            } catch (const std::invalid_argument&) {
                return 0;
            }
            throw std::runtime_error("The bind did not reject a buffer owned by another device");
        }

        if (check_non_common) {
            auto buffer = device.create_buffer(4096);
            const std::array<std::byte, 4096> bytes{std::byte{0x37}};
            device.enqueue_upload(buffer, 0, bytes);
            auto fence = device.bind_buffer_srv(buffer);
            device.wait_fence(fence);
            require(device.readback(buffer, 0, bytes.size()) == std::vector<std::byte>(bytes.begin(), bytes.end()),
                    "Async COPY followed by native bind changed the bytes");
            device.transition_buffer(buffer, project6::rhi::ResourceState::CopySource);
            device.wait_idle();
            fence = device.bind_buffer_srv(buffer);
            device.wait_fence(fence);
            device.check_gpu_validation();
            return 0;
        }

        // Advance the COPY timeline so the routed upload's fence is distinct.
        auto scratch = device.create_buffer(0x40);
        std::array<std::byte, 0x40> scratch_bytes{};
        device.upload(scratch, 0, scratch_bytes);

        AdapterActivationOptions options;
        options.opt_in_enabled = true;
        options.build_identity = {ScarlettBuildConstants::kTimeDateStamp, ScarlettBuildConstants::kImageBase,
                                  ScarlettBuildConstants::kImageSize,
                                  std::string(ScarlettBuildConstants::kSha256)};
        ScarlettRhiBridge bridge(device, options);

        std::ofstream out(trace_path, std::ios::binary);
        require(out.good(), "Cannot open the cooperative trace path");
        RendererTraceRecorderOptions recorder_options;
        recorder_options.origin_kind = "authored_fixture";
        recorder_options.session_id = "cooperative-authored";
        recorder_options.origin_id = "cooperative-authored-fixture";
        recorder_options.capture_run_id = "capture-cooperative-authored-0001";
        recorder_options.build_id = "sha256:" + std::string(ScarlettBuildConstants::kSha256);
        recorder_options.source = "cooperative-host:warp-authored-fixture";
        RendererTraceRecorder recorder(out, recorder_options);
        CooperativeHost host(device, bridge, recorder);

        std::array<std::byte, 4096> backing{};
        for (std::size_t i = 0; i < backing.size(); ++i) {
            backing[i] = std::byte{static_cast<unsigned char>((i * 7U) ^ 0x5a)};
        }
        constexpr GuestGpuAddress guest_gpu{0x2000041000ULL};
        constexpr std::uint64_t object_identity = 0x7f001000ULL;
        constexpr std::uint64_t original_resource = 0x2468ace0ULL;
        const auto created = host.created(
            ObservedBufferBinding{object_identity, original_resource,
                                  GuestCpuAddress{reinterpret_cast<std::uintptr_t>(backing.data())}, guest_gpu},
            backing, "0x4ec5496");
        require(created.has_value(), "The authored grcBuffer was not routed");

        if (check_release_before_bind) {
            BufferRetirement wrong{};
            wrong.resource = original_resource + 1;
            wrong.backing = reinterpret_cast<std::uintptr_t>(backing.data());
            host.released(*created, "0x2496d47", 0, &wrong);
            require(bridge.find_by_guest_gpu(guest_gpu) == created,
                    "A different original lifetime detached the routed buffer");
            host.released(*created, "0x2496d47", 0);
            host.flush();
            require(!bridge.find_by_guest_gpu(guest_gpu).has_value(),
                    "An unselected destroyed buffer kept its guest GPU registration");
            const auto reuse = host.created(
                ObservedBufferBinding{object_identity, original_resource,
                    GuestCpuAddress{reinterpret_cast<std::uintptr_t>(backing.data())}, guest_gpu},
                backing, "0x4ec5496");
            require(reuse && *reuse != *created, "A retired address could not be registered as a new identity");
            host.released(*created, "0x2496d47", 0);
            require(bridge.find_by_guest_gpu(guest_gpu) == reuse, "Old release detached the newer registration");
            host.released(*reuse, "0x2496d47", 0);
            return 0;
        }

        require(!host.bind(guest_gpu.value + 0x80),
                "Bound an address that does not belong to a routed buffer");
        require(host.bind(guest_gpu.value), "The native root-SRV bind failed");
        require(host.has_selection() && host.selected_resource() == created->value,
                "The selection did not carry the same resource identity");
        require(host.last_bound_fence() != 0, "The native bind signalled no DIRECT fence");
        require(device.completed_fence() >= host.last_bound_fence(),
                "The submitted bind fence was never observed complete");

        const auto readback = bridge.readback_buffer(*created, 0, backing.size());
        require(readback == std::vector<std::byte>(backing.begin(), backing.end()),
                "The native bind or readback changed the routed bytes");

        host.flush();
        require(bridge.find_by_guest_gpu(guest_gpu) == created,
                "Flush synthesized a release across a still-live resource");
        const auto pending_gate = device.current_fence() + 1;
        host.released(*created, "0x2496d47", pending_gate);
        host.flush();
        require(bridge.pending_retirement_count() == 1, "Future retirement fence was ignored");
        const auto reap_fence = device.bind_buffer_srv(scratch);
        require(reap_fence == pending_gate, "Fixture did not advance the exact retirement gate");
        device.wait_fence(reap_fence);
        host.flush();
        require(bridge.pending_retirement_count() == 0, "Reclamation did not follow the observed fence");
        require(!bridge.find_by_guest_gpu(guest_gpu).has_value(),
                "The released buffer kept its guest GPU address");
        out.close();
        require(out.good(), "Writing the cooperative trace failed");

        if (validate) device.check_gpu_validation();
        std::cout << "Cooperative fixture: one routed buffer, native root-SRV bind and fence-gated reclamation\n"
                  << "trace=" << trace_path << " resource=" << created->value
                  << " bind_fence=" << host.last_bound_fence() << '\n'
                  << "no game draw or present observed; frame lifecycle stays incomplete\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "cooperative host fixture failed: " << error.what() << '\n';
        return 1;
    }
}

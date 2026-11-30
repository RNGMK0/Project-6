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

using namespace project6::rage_runtime;
using namespace project6::scarlett_abi;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

template <typename T, std::size_t N>
void set(std::array<std::byte, N>& storage, std::size_t offset, T value) {
    std::memcpy(storage.data() + offset, &value, sizeof(value));
}

} // namespace

// Replays the authored WARP buffer-routing lifecycle through the cooperative
// callbacks' native half and records it. There is deliberately no draw or
// present: the trace is a buffer-lifecycle capture, so the validator must
// report the frame path incomplete until a real draw and present exist.
int main(int argc, char** argv) {
    const std::string trace_path = argc > 1 ? argv[1] : "renderer-trace-warp.jsonl";
    try {
        project6::rhi::Device device(project6::rhi::Adapter::Warp);
        AdapterActivationOptions options;
        options.opt_in_enabled = true;
        options.build_identity = {ScarlettBuildConstants::kTimeDateStamp, ScarlettBuildConstants::kImageBase,
            ScarlettBuildConstants::kImageSize, std::string(ScarlettBuildConstants::kSha256)};
        ScarlettRhiBridge bridge(device, options);

        std::array<std::byte, 0x40> object{};
        std::array<std::byte, 0x20> initializer{};
        std::array<std::byte, 64> backing{};
        for (std::size_t i = 0; i < backing.size(); ++i) {
            backing[i] = std::byte{static_cast<unsigned char>(i ^ 0x9d)};
        }
        const GuestCpuAddress guest_cpu{reinterpret_cast<std::uintptr_t>(backing.data())};
        constexpr GuestGpuAddress guest_gpu{0x2000000040ull};
        constexpr std::uint64_t original_resource = 0x31415926;
        const auto object_identity = reinterpret_cast<std::uintptr_t>(object.data());
        set(object, 0x08, std::uint32_t{16});
        set(object, 0x0c, std::uint16_t{4});
        set(object, 0x18, guest_cpu.value);
        set(initializer, 0x10, guest_cpu.value);
        set(initializer, 0x18, static_cast<std::uint64_t>(backing.size()));

        const auto created = bridge.create_observed_buffer(
            ObservedBufferBinding{object_identity, original_resource, guest_cpu, guest_gpu}, backing);
        require(created.has_value(), "Did not create the authored observed buffer");
        const auto& id = *created;

        const auto transfers = bridge.transfer_log();
        require(!transfers.empty() && transfers.back().target == id,
                "The native upload did not record its observed transfer fence");
        const std::uint64_t upload_fence = transfers.back().fence_value;

        std::ofstream out(trace_path, std::ios::binary);
        require(out.good(), "Cannot open the trace output path");
        RendererTraceRecorderOptions recorder_options;
        recorder_options.build_id = "sha256:" + std::string(ScarlettBuildConstants::kSha256);
        RendererTraceRecorder recorder(out, recorder_options);

        recorder.buffer_created("grc-buffer", 1U, id.value, guest_cpu.value, guest_gpu.value, "0x4ec5496");
        recorder.buffer_upload("grc-buffer", 1U, "copy-q", "copy", {"copy-q", upload_fence}, "copy-sub-1");

        // The authored path uploads synchronously; observe both queue frontiers
        // rather than assuming either value.
        device.wait_idle();
        const std::uint64_t upload_completed = device.completed_fence();
        recorder.buffer_fence_completed("grc-buffer", 1U, {"copy-q", upload_fence});
        recorder.buffer_synchronize("grc-buffer", 1U, "copy-q", "direct-q",
                                    {"copy-q", upload_fence}, {"direct-q", upload_completed});

        require(bridge.find_by_guest_gpu(guest_gpu) == id,
                "The native binding did not resolve from the observed guest GPU address");
        require(bridge.readback_buffer(id, 0, backing.size()) == std::vector<std::byte>(backing.begin(), backing.end()),
                "Native WARP readback changed the observed backing bytes");
        recorder.buffer_bind("grc-buffer", 1U, "direct-q", "direct", "cl-frame-1", "frame-1", "sub-1");

        // A real GPU read is the last use. Its fence is the device frontier.
        (void)bridge.readback_buffer(id, 0, backing.size());
        const std::uint64_t last_use = device.current_fence();
        recorder.buffer_last_use("grc-buffer", 1U, "direct-q", {"direct-q", last_use}, "sub-1");

        recorder.buffer_release_requested("grc-buffer", 1U, "0x2496d47", "destroy");
        bridge.schedule_retire(id, device.current_fence());
        require(!bridge.find_by_guest_gpu(guest_gpu),
                "The release request did not detach the guest GPU lookup");

        // Reclamation is recorded only after the host observes completion.
        device.wait_idle();
        const std::uint64_t completed = device.completed_fence();
        recorder.buffer_fence_completed("grc-buffer", 1U, {"direct-q", completed});
        const std::size_t retired = bridge.retire_completed_fences(completed);
        require(retired == 1U && bridge.pending_retirement_count() == 0U,
                "Native reclamation did not follow the observed fence completion");
        recorder.buffer_reclaimed("grc-buffer", 1U, {"direct-q", completed});
        recorder.flush();
        out.close();
        require(out.good(), "Writing the renderer trace failed");

        std::cout << "Recorded one buffer lifecycle to " << trace_path << '\n'
                  << "buffer_created resource=" << id.value << " upload_fence=" << upload_fence
                  << " last_use=" << last_use << " reclaimed_at=" << completed << '\n'
                  << "frame lifecycle intentionally has no draw or present\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "renderer trace recorder failed: " << error.what() << '\n';
        return 1;
    }
}

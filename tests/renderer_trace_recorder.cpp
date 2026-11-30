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
// callbacks' native half and records it. There is deliberately no native bind,
// draw, or present: the trace is upload, address resolution, readback and
// fence-gated retirement. The validator must therefore report the buffer
// lifecycle incomplete at `buffer_bind` and the frame path incomplete until a
// real draw and present exist.
//
// The native upload's fence comes from Device::copy_fence_observation(). The
// bridge's TransferRecord::fence_value is only a transfer-log sequence number
// and is intentionally not used as a fence.
int main(int argc, char** argv) {
    const std::string trace_path = argc > 1 ? argv[1] : "renderer-trace-warp.jsonl";
    try {
        project6::rhi::Device device(project6::rhi::Adapter::Warp);

        // Advance the COPY timeline with an unrelated raw upload so the created
        // buffer's native fence cannot be confused with the bridge counter.
        auto scratch = device.create_buffer(0x40);
        std::array<std::byte, 0x40> scratch_bytes{};
        device.upload(scratch, 0, scratch_bytes);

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
                "The native upload did not record its bridge transfer entry");
        const std::uint64_t transfer_counter = transfers.back().fence_value;
        const auto upload_fences = device.copy_fence_observation();
        require(upload_fences.submitted != 0U, "The native upload signalled no COPY fence");
        require(upload_fences.submitted != transfer_counter,
                "The bridge transfer counter was used as the COPY fence");
        require(upload_fences.completed >= upload_fences.submitted,
                "The synchronous upload did not observe COPY completion");

        std::ofstream out(trace_path, std::ios::binary);
        require(out.good(), "Cannot open the trace output path");
        RendererTraceRecorderOptions recorder_options;
        recorder_options.build_id = "sha256:" + std::string(ScarlettBuildConstants::kSha256);
        RendererTraceRecorder recorder(out, recorder_options);

        recorder.buffer_created("grc-buffer", 1U, id.value, guest_cpu.value, guest_gpu.value, "0x4ec5496");
        recorder.buffer_upload("grc-buffer", 1U, "copy-q", "copy",
                               {"copy-q", upload_fences.submitted}, "copy-sub-1");
        // The authored path uploads synchronously and waits on the CPU for the
        // COPY fence. That observed wait is completion evidence, recorded apart
        // from the submission.
        recorder.buffer_wait_observed("grc-buffer", 1U, "cpu", {"copy-q", upload_fences.completed});

        require(bridge.find_by_guest_gpu(guest_gpu) == id,
                "The native binding did not resolve from the observed guest GPU address");
        recorder.buffer_address_resolved("grc-buffer", 1U, guest_gpu.value, "direct-q");

        const auto direct_before = device.current_fence();
        const auto readback = bridge.readback_buffer(id, 0, backing.size());
        require(readback == std::vector<std::byte>(backing.begin(), backing.end()),
                "Native WARP readback changed the observed backing bytes");
        // Device::readback records CopyBufferRegion on its DIRECT transfer list.
        // This fixture owns the device and submits no other work inside this interval.
        const auto readback_fence = device.current_fence();
        const auto direct_completed = device.completed_fence();
        require(readback_fence > direct_before && direct_completed >= readback_fence,
                "Readback did not submit and complete a DIRECT fence");
        require(device.copy_fence_observation().submitted == upload_fences.submitted,
                "Readback unexpectedly advanced the COPY timeline");
        recorder.buffer_readback("grc-buffer", 1U, "direct-q", "direct",
                                 {"direct-q", readback_fence}, readback.size());
        recorder.buffer_fence_completed("grc-buffer", 1U, {"direct-q", direct_completed});

        recorder.buffer_release_requested("grc-buffer", 1U, "0x2496d47", "destroy");
        bridge.schedule_retire(id, device.current_fence());
        require(!bridge.find_by_guest_gpu(guest_gpu),
                "The release request did not detach the guest GPU lookup");

        // Reclamation is recorded only after the host observes completion.
        device.wait_idle();
        const std::uint64_t completed = device.completed_fence();
        require(completed >= readback_fence, "DIRECT completion regressed before reclamation");
        const std::size_t retired = bridge.retire_completed_fences(completed);
        require(retired == 1U && bridge.pending_retirement_count() == 0U,
                "Native reclamation did not follow the observed fence completion");
        recorder.buffer_reclaimed("grc-buffer", 1U, {"direct-q", completed});
        recorder.flush();
        out.close();
        require(out.good(), "Writing the renderer trace failed");

        std::cout << "Recorded one buffer lifecycle to " << trace_path << '\n'
                  << "buffer_created resource=" << id.value
                  << " transfer_counter=" << transfer_counter
                  << " upload_fence=" << upload_fences.submitted
                  << " upload_completed=" << upload_fences.completed
                  << " readback_fence=" << readback_fence
                  << " reclaimed_at=" << completed << '\n'
                  << "no native bind, draw or present observed; validator stays incomplete\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "renderer trace recorder failed: " << error.what() << '\n';
        return 1;
    }
}

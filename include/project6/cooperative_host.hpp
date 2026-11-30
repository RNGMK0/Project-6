#pragma once

#include "project6/rage_runtime.hpp"
#include "project6/renderer_trace_recorder.hpp"
#include "project6/scarlett_rhi_adapter.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace project6::cooperative {

// Drives one game-created grcBuffer through the native Project 6 path and
// writes the renderer trace only for the first buffer the game actually binds
// at its verified graphics root-SRV operation.
//
// Creation is buffered until a bind resolves by guest GPU address. That keeps
// the trace free of unrelated engine buffers and still emits
// creation -> upload -> synchronize -> bind in the order the validator checks.
class CooperativeHost {
public:
    CooperativeHost(project6::rhi::Device& device, scarlett_abi::ScarlettRhiBridge& bridge,
                    rage_runtime::RendererTraceRecorder& recorder);

    // Copies are made by the caller while the original backing is protected.
    // Returns the routed native identity, or empty when the bridge rejects it.
    std::optional<scarlett_abi::HostResourceId> created(
        const scarlett_abi::ObservedBufferBinding& binding, std::span<const std::byte> initial_bytes,
        std::string_view call_rva);

    // Called at the verified graphics root-SRV operation. Performs a real
    // native bind + DIRECT submission when the guest GPU address belongs to a
    // recorded creation.
    bool bind(std::uint64_t guest_gpu_address, std::string_view command_list_id);

    // Called after the original release returns and its resource field cleared.
    void released(scarlett_abi::HostResourceId id, std::string_view call_rva,
                  std::uint64_t completion_fence);

    // Emits the trace for the selected buffer. Safe to call more than once.
    void flush();

    [[nodiscard]] bool has_selection() const noexcept { return selected_.has_value(); }
    [[nodiscard]] std::uint64_t selected_resource() const noexcept {
        return selected_ ? selected_->resource.value : 0ULL;
    }
    [[nodiscard]] std::uint64_t last_bound_fence() const noexcept { return bound_fence_; }

private:
    struct Candidate {
        std::string id;
        std::uint32_t generation = 1;
        scarlett_abi::HostResourceId resource{};
        scarlett_abi::ObservedBufferBinding binding{};
        std::uint64_t upload_submitted = 0;
        std::uint64_t upload_completed = 0;
        std::string call_rva;
        bool emitted = false;
    };

    void emit_creation(Candidate& candidate);
    std::string next_buffer_id();

    project6::rhi::Device& device_;
    scarlett_abi::ScarlettRhiBridge& bridge_;
    rage_runtime::RendererTraceRecorder& recorder_;
    std::map<std::uint64_t, Candidate> candidates_;
    std::optional<Candidate> selected_;
    std::uint64_t next_buffer_ = 1;
    std::uint64_t bound_fence_ = 0;
    bool released_ = false;
    bool any_emitted_ = false;
};

} // namespace project6::cooperative

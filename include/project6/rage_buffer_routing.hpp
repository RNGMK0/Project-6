#pragma once

#include "project6/rage_runtime.hpp"
#include "project6/scarlett_rhi_adapter.hpp"

namespace project6::rage_runtime {

struct BufferBackingSnapshot {
    scarlett_abi::GuestCpuAddress original_address;
    std::span<const std::byte> bytes;
};

struct BufferRetirementTicket {
    std::uint64_t observation;
    scarlett_abi::HostResourceId expected_resource;
};

// Explicitly opt in from a cooperative host. The passive session and native
// bridge must outlive this adapter and all outstanding callbacks. Callbacks
// run around the verified original operations on the owning engine thread.
class BufferRouting {
public:
    BufferRouting(const PassiveSession& session, scarlett_abi::ScarlettRhiBridge& bridge) noexcept;

    // Complete a p6_rage_begin_buffer_v1 ticket. The host supplies a bounded
    // snapshot of the original backing taken while its lifetime is protected.
    [[nodiscard]] std::optional<scarlett_abi::HostResourceId> finish_creation(const void* original_return,
        const void* buffer, std::uint64_t invocation, std::uint8_t original_al, BufferBackingSnapshot snapshot);

    // Empty means this operation is outside the routed set. If the original
    // call unwinds, pass the observation token to the passive cancellation API.
    [[nodiscard]] std::optional<BufferRetirementTicket> begin_retirement(
        const void* original_return, const void* buffer) const noexcept;
    // Completion fence is the host's last-use retirement gate. The bridge also
    // keeps the resource through completion of the native submission fence.
    bool finish_retirement(const void* original_return, const void* buffer,
        BufferRetirementTicket ticket, std::uint64_t completion_fence);

private:
    const PassiveSession& session_;
    scarlett_abi::ScarlettRhiBridge& bridge_;
};

} // namespace project6::rage_runtime

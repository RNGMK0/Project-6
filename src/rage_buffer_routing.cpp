#include "project6/rage_buffer_routing.hpp"

namespace project6::rage_runtime {

BufferRouting::BufferRouting(const PassiveSession& session, scarlett_abi::ScarlettRhiBridge& bridge) noexcept
    : session_(session), bridge_(bridge) {}

std::optional<scarlett_abi::HostResourceId> BufferRouting::finish_creation(const void* original_return,
    const void* buffer, std::uint64_t invocation, std::uint8_t original_al, BufferBackingSnapshot snapshot) {
    BufferObservation observation{};
    BufferBinding binding{};
    if (p6_rage_finish_buffer_with_binding_v1(&session_, original_return, buffer, invocation, original_al,
            &observation, &binding) != BufferProbeStatus::Accepted ||
        observation.result != BufferResult::ResourceBearing || observation.usage_flags != 0 ||
        observation.backing_bytes != observation.resource_width || snapshot.bytes.size() != observation.backing_bytes ||
        snapshot.original_address.value != binding.backing) return std::nullopt;

    return bridge_.create_observed_buffer({reinterpret_cast<std::uintptr_t>(buffer), binding.resource,
        snapshot.original_address, scarlett_abi::GuestGpuAddress{binding.gpu_address}}, snapshot.bytes);
}

std::optional<BufferRetirementTicket> BufferRouting::begin_retirement(
    const void* original_return, const void* buffer) const noexcept {
    const auto expected = bridge_.find_observed_buffer(reinterpret_cast<std::uintptr_t>(buffer));
    std::uint64_t observation = 0;
    if (!expected || p6_rage_begin_buffer_retirement_v1(&session_, original_return, buffer, &observation) !=
        BufferProbeStatus::Accepted) return std::nullopt;
    return BufferRetirementTicket{observation, *expected};
}

bool BufferRouting::finish_retirement(const void* original_return, const void* buffer,
    BufferRetirementTicket ticket, std::uint64_t completion_fence) {
    BufferRetirement observation{};
    if (p6_rage_finish_buffer_retirement_v1(&session_, original_return, buffer, ticket.observation, &observation) !=
        BufferProbeStatus::Accepted) return false;
    return bridge_.retire_observed_buffer(ticket.expected_resource, reinterpret_cast<std::uintptr_t>(buffer),
        observation.resource, scarlett_abi::GuestCpuAddress{observation.backing}, completion_fence);
}

} // namespace project6::rage_runtime

#include "project6/cooperative_host.hpp"

#include <stdexcept>
#include <utility>

namespace project6::cooperative {
namespace {

std::string decimal(std::uint64_t value) { return std::to_string(value); }

} // namespace

CooperativeHost::CooperativeHost(project6::rhi::Device& device, scarlett_abi::ScarlettRhiBridge& bridge,
                                 rage_runtime::RendererTraceRecorder& recorder)
    : device_(device), bridge_(bridge), recorder_(recorder) {}

std::string CooperativeHost::next_buffer_id() {
    return "grc-buffer-" + decimal(next_buffer_++);
}

std::optional<scarlett_abi::HostResourceId> CooperativeHost::created(
    const scarlett_abi::ObservedBufferBinding& binding, std::span<const std::byte> initial_bytes,
    std::string_view call_rva) {
    if (initial_bytes.empty() || initial_bytes.size() > (64ULL << 20)) {
        return std::nullopt;
    }
    // One routed generation per original object/address. A later recycled
    // object with the same identities is a new generation and is ignored once
    // the first candidate has been selected.
    if (selected_.has_value() && selected_->binding.object == binding.object) {
        return std::nullopt;
    }
    const auto id = bridge_.create_observed_buffer(binding, initial_bytes);
    if (!id) {
        return std::nullopt;
    }
    const auto fences = device_.copy_fence_observation();
    if (fences.submitted == 0) {
        return std::nullopt;
    }
    Candidate candidate;
    candidate.id = next_buffer_id();
    candidate.resource = *id;
    candidate.binding = binding;
    candidate.upload_submitted = fences.submitted;
    candidate.upload_completed = fences.completed;
    candidate.call_rva = std::string(call_rva);
    // Emit the first routed game buffer immediately and flush. XCL ends the
    // process from its run timer without returning from the title entry point,
    // so a shutdown-only flush would lose the evidence. A later root-SRV bind
    // appends to this record; a missing bind is reported at `buffer_bind`.
    if (!any_emitted_) {
        any_emitted_ = true;
        emit_creation(candidate);
        recorder_.flush();
    }
    candidates_.emplace(id->value, candidate);
    return id;
}

void CooperativeHost::emit_creation(Candidate& candidate) {
    if (candidate.emitted) {
        return;
    }
    candidate.emitted = true;
    recorder_.buffer_created(candidate.id, candidate.generation, candidate.resource.value,
                             candidate.binding.backing.value, candidate.binding.gpu_address.value,
                             candidate.call_rva);
    recorder_.buffer_upload(candidate.id, candidate.generation, "copy-q", "copy",
                            {"copy-q", candidate.upload_submitted},
                            "copy-sub-" + decimal(candidate.upload_submitted));
    // The bridge upload is synchronous: the observed COPY completion is the
    // CPU wait, recorded separately from the submission.
    recorder_.buffer_wait_observed(candidate.id, candidate.generation, "cpu",
                                   {"copy-q", candidate.upload_completed});
    // The DIRECT consumer is ordered after the observed COPY completion. The
    // wait value is the DIRECT timeline value the bind submission starts from.
    recorder_.buffer_synchronize(candidate.id, candidate.generation, "copy-q", "direct-q",
                                 {"copy-q", candidate.upload_submitted}, {"direct-q", 0});
}

bool CooperativeHost::bind(std::uint64_t guest_gpu_address, std::string_view command_list_id) {
    if (selected_.has_value()) {
        return false;
    }
    const auto id = bridge_.find_by_guest_gpu(scarlett_abi::GuestGpuAddress{guest_gpu_address});
    if (!id) {
        return false;
    }
    const auto it = candidates_.find(id->value);
    if (it == candidates_.end()) {
        return false;
    }
    emit_creation(it->second);

    std::uint64_t fence = 0;
    if (!bridge_.bind_observed_buffer_srv(*id, &fence) || fence == 0) {
        return false;
    }
    recorder_.buffer_address_resolved(it->second.id, it->second.generation, guest_gpu_address,
                                      "direct-q");
    recorder_.buffer_bind(it->second.id, it->second.generation, "direct-q", "direct",
                          command_list_id, "frame-unobserved",
                          "bind-sub-" + decimal(fence));
    recorder_.buffer_last_use(it->second.id, it->second.generation, "direct-q", {"direct-q", fence},
                              "bind-sub-" + decimal(fence));
    device_.wait_fence(fence);
    const auto completed = device_.completed_fence();
    recorder_.buffer_fence_completed(it->second.id, it->second.generation, {"direct-q", completed});
    selected_ = it->second;
    bound_fence_ = fence;
    return true;
}

void CooperativeHost::released(scarlett_abi::HostResourceId id, std::string_view call_rva,
                               std::uint64_t completion_fence) {
    if (!selected_.has_value() || selected_->resource != id || released_) {
        return;
    }
    if (completion_fence == 0) {
        completion_fence = device_.current_fence();
    }
    released_ = true;
    recorder_.buffer_release_requested(selected_->id, selected_->generation, call_rva, "destroy");
    bridge_.schedule_retire(id, completion_fence);
    device_.wait_idle();
    const auto completed = device_.completed_fence();
    const auto reclaimed = bridge_.retire_completed_fences(completed);
    if (reclaimed == 0) {
        // The bridge can keep a resource on its own host fence; observe it
        // again rather than claiming a reclamation that did not happen.
        device_.wait_idle();
    }
    recorder_.buffer_reclaimed(selected_->id, selected_->generation, {"direct-q", completed});
}

void CooperativeHost::flush() {
    if (!selected_.has_value()) {
        // No routed root-SRV bind was observed. Still record the first routed
        // game buffer's creation, upload and COPY completion so the trace shows
        // exactly how far the live path reached (INCOMPLETE at buffer_bind).
        if (!candidates_.empty()) {
            emit_creation(candidates_.begin()->second);
            recorder_.flush();
        }
        return;
    }
    if (!released_) {
        // Keep the release observable even if the title exits before its
        // destructor: the request is what the host saw, and reclamation is
        // only emitted after an observed completion.
        recorder_.buffer_release_requested(selected_->id, selected_->generation, "shutdown",
                                           "process_exit");
        bridge_.schedule_retire(selected_->resource, device_.current_fence());
        device_.wait_idle();
        const auto completed = device_.completed_fence();
        bridge_.retire_completed_fences(completed);
        recorder_.buffer_reclaimed(selected_->id, selected_->generation, {"direct-q", completed});
        released_ = true;
    }
    recorder_.flush();
}

} // namespace project6::cooperative

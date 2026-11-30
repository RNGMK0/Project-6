#include "project6/cooperative_host.hpp"

#include <limits>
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
    const std::lock_guard lock(mutex_);
    observe_retirements();
    if (selected_) {
        return std::nullopt;
    }
    Candidate candidate;
    candidate.id = next_buffer_id();
    candidate.binding = binding;
    candidate.call_rva = std::string(call_rva);
    const auto id = bridge_.create_observed_buffer(binding, initial_bytes, &candidate.upload_submitted);
    if (!id) {
        return std::nullopt;
    }
    candidate.resource = *id;
    auto& recorded = candidates_.emplace(id->value, std::move(candidate)).first->second;
    if (!any_emitted_) {
        any_emitted_ = true;
        emit_creation(recorded);
        recorder_.flush();
    }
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
                                   {"copy-q", candidate.upload_submitted});
}

bool CooperativeHost::bind(std::uint64_t guest_gpu_address) {
    const std::lock_guard lock(mutex_);
    observe_retirements();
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
                          "p6-native-srv-list-" + decimal(fence), "frame-unobserved",
                          "bind-sub-" + decimal(fence));
    recorder_.buffer_last_use(it->second.id, it->second.generation, "direct-q", {"direct-q", fence},
                              "bind-sub-" + decimal(fence));
    selected_ = *id;
    bound_fence_ = fence;
    device_.wait_fence(fence);
    const auto completed = device_.completed_fence();
    if (completed != std::numeric_limits<std::uint64_t>::max() && completed >= fence) {
        recorder_.buffer_fence_completed(it->second.id, it->second.generation, {"direct-q", completed});
    }
    recorder_.flush();
    return true;
}

void CooperativeHost::released(scarlett_abi::HostResourceId id, std::string_view call_rva,
                               std::uint64_t completion_fence,
                               const rage_runtime::BufferRetirement* original) {
    const std::lock_guard lock(mutex_);
    const auto found = candidates_.find(id.value);
    if (found == candidates_.end() || found->second.retirement_fence) {
        return;
    }
    auto& candidate = found->second;
    if (original) {
        if (!bridge_.retire_observed_buffer(id, candidate.binding.object, original->resource,
                                            scarlett_abi::GuestCpuAddress{original->backing},
                                            completion_fence)) return;
    } else {
        bridge_.schedule_retire(id, completion_fence);
    }
    candidate.retirement_fence = completion_fence;
    if (candidate.emitted) {
        recorder_.buffer_release_requested(candidate.id, candidate.generation, call_rva, "destroy");
    }
    observe_retirements();
    recorder_.flush();
}

void CooperativeHost::observe_retirements() {
    const auto completed = device_.completed_fence();
    if (completed == std::numeric_limits<std::uint64_t>::max()) return;
    for (auto it = candidates_.begin(); it != candidates_.end();) {
        auto& candidate = it->second;
        if (!candidate.retirement_fence || !bridge_.retire_completed_resource(candidate.resource, completed)) {
            ++it;
            continue;
        }
        if (candidate.emitted) {
            const bool direct = (selected_ && *selected_ == candidate.resource) || *candidate.retirement_fence != 0;
            const rage_runtime::RendererTraceFence fence = direct
                ? rage_runtime::RendererTraceFence{"direct-q", completed}
                : rage_runtime::RendererTraceFence{"copy-q", candidate.upload_submitted};
            if (direct) recorder_.buffer_fence_completed(candidate.id, candidate.generation, fence);
            recorder_.buffer_reclaimed(candidate.id, candidate.generation, fence);
        }
        it = candidates_.erase(it);
    }
}

void CooperativeHost::flush() {
    const std::lock_guard lock(mutex_);
    observe_retirements();
    recorder_.flush();
}

bool CooperativeHost::has_selection() const {
    const std::lock_guard lock(mutex_);
    return selected_.has_value();
}

std::uint64_t CooperativeHost::selected_resource() const {
    const std::lock_guard lock(mutex_);
    return selected_ ? selected_->value : 0ULL;
}

std::uint64_t CooperativeHost::last_bound_fence() const {
    const std::lock_guard lock(mutex_);
    return bound_fence_;
}

} // namespace project6::cooperative

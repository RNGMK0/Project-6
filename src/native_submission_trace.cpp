#include "project6/native_submission_trace.hpp"

#include <string>

namespace project6::rage_runtime {

namespace {

bool is_valid_queue_kind(std::string_view kind) noexcept {
    return kind == "direct" || kind == "copy" || kind == "compute";
}

const rhi::SubmissionResourceRef* find_resource(const rhi::SubmissionReceipt& receipt,
                                                std::uint64_t resource_id,
                                                std::uint32_t expected_generation) noexcept {
    if (resource_id == 0ULL || expected_generation == 0U) {
        return nullptr;
    }
    for (const auto& ref : receipt.resources) {
        if (ref.resource_id == resource_id) {
            return ref.generation == expected_generation ? &ref : nullptr;
        }
    }
    return nullptr;
}

std::string resolve_buffer_id(std::uint64_t resource_id, std::string_view override_id) {
    if (!override_id.empty()) {
        return std::string(override_id);
    }
    return native_buffer_trace_id(resource_id);
}

} // namespace

bool is_valid_submission_receipt(const rhi::SubmissionReceipt& receipt) noexcept {
    if (!receipt.recorded || !receipt.submitted) {
        return false;
    }
    if (receipt.submission_id == 0ULL || receipt.device_luid == 0ULL ||
        receipt.command_list_id == 0ULL || receipt.fence_value == 0ULL) {
        return false;
    }
    if (receipt.queue_identity.empty() || !is_valid_queue_kind(receipt.queue_type)) {
        return false;
    }
    return true;
}

std::string native_buffer_trace_id(std::uint64_t resource_id) {
    return "native-buf-" + std::to_string(resource_id);
}

RendererTraceFence submission_fence(const rhi::SubmissionReceipt& receipt) {
    return RendererTraceFence{receipt.queue_identity, receipt.fence_value};
}

bool record_submission(RendererTraceRecorder& recorder, const rhi::SubmissionReceipt& receipt,
                       std::string_view frame_id, std::string_view session_id) {
    if (!is_valid_submission_receipt(receipt) || frame_id.empty()) {
        return false;
    }
    recorder.command_list_submitted(
        session_id, std::to_string(receipt.submission_id), frame_id, receipt.queue_identity,
        receipt.queue_type, std::to_string(receipt.command_list_id), submission_fence(receipt),
        receipt.device_luid);
    return true;
}

bool record_submission_resource_use(RendererTraceRecorder& recorder,
                                    const rhi::SubmissionReceipt& receipt,
                                    std::uint64_t resource_id, std::uint32_t expected_generation,
                                    std::string_view frame_id, std::string_view buffer_id) {
    if (!is_valid_submission_receipt(receipt) || frame_id.empty()) {
        return false;
    }
    const auto* ref = find_resource(receipt, resource_id, expected_generation);
    if (ref == nullptr) {
        return false;
    }
    const std::string id = resolve_buffer_id(resource_id, buffer_id);
    const std::string submission_id = std::to_string(receipt.submission_id);
    recorder.buffer_bind(id, ref->generation, receipt.queue_identity, receipt.queue_type,
                         std::to_string(receipt.command_list_id), frame_id, submission_id);
    recorder.buffer_last_use(id, ref->generation, receipt.queue_identity, submission_fence(receipt),
                             submission_id);
    return true;
}

bool record_submission_resource_completed(RendererTraceRecorder& recorder,
                                          const rhi::Device& device,
                                          const rhi::SubmissionReceipt& receipt,
                                          std::uint64_t resource_id,
                                          std::uint32_t expected_generation,
                                          std::string_view buffer_id) {
    if (!is_valid_submission_receipt(receipt)) {
        return false;
    }
    if (receipt.device_luid != device.adapter_info().luid) {
        return false;
    }
    const auto* ref = find_resource(receipt, resource_id, expected_generation);
    if (ref == nullptr || !device.submission_complete(receipt.submission_id)) {
        return false;
    }
    recorder.buffer_fence_completed(resolve_buffer_id(resource_id, buffer_id), ref->generation,
                                    submission_fence(receipt));
    return true;
}

bool record_submission_resource_reclaimed(RendererTraceRecorder& recorder,
                                          const rhi::Device& device,
                                          const rhi::SubmissionReceipt& receipt,
                                          std::uint64_t resource_id,
                                          std::uint32_t expected_generation,
                                          std::string_view buffer_id) {
    if (!is_valid_submission_receipt(receipt)) {
        return false;
    }
    if (receipt.device_luid != device.adapter_info().luid) {
        return false;
    }
    const auto* ref = find_resource(receipt, resource_id, expected_generation);
    if (ref == nullptr || !device.submission_complete(receipt.submission_id)) {
        return false;
    }
    recorder.buffer_reclaimed(resolve_buffer_id(resource_id, buffer_id), ref->generation,
                              submission_fence(receipt));
    return true;
}

} // namespace project6::rage_runtime

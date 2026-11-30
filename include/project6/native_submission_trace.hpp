#pragma once

#include "project6/renderer_trace_recorder.hpp"
#include "project6/rhi.hpp"

#include <cstdint>
#include <string>
#include <string_view>

namespace project6::rage_runtime {

/// Validates that a receipt represents a real, well-formed `ExecuteCommandLists` submission
/// (recorded, submitted, non-zero device LUID, submission id, command list id, fence value,
/// non-empty queue identity, and a recognized lowercase queue kind: "direct", "copy", "compute").
[[nodiscard]] bool is_valid_submission_receipt(const rhi::SubmissionReceipt& receipt) noexcept;

/// Canonical buffer trace identifier derived from a backend resource id.
[[nodiscard]] std::string native_buffer_trace_id(std::uint64_t resource_id);

/// The fence identity of a real backend submission, in recorder form. Never synthesized.
[[nodiscard]] RendererTraceFence submission_fence(const rhi::SubmissionReceipt& receipt);

/// Emits one `command_list_submitted` event for a receipt that actually reached
/// `ExecuteCommandLists`. Returns false (and writes nothing) for invalid or recording-only
/// receipts. This does not emit a draw or a present: those require the engine path and are
/// separate evidence.
bool record_submission(RendererTraceRecorder& recorder, const rhi::SubmissionReceipt& receipt,
                       std::string_view frame_id, std::string_view session_id = {});

/// Emits `buffer_bind` and `buffer_last_use` for one resource referenced by a validated
/// `SubmissionReceipt`. Returns false and writes nothing if the receipt is invalid, does not
/// contain `resource_id`, or has a stale/mismatched `expected_generation`.
bool record_submission_resource_use(RendererTraceRecorder& recorder,
                                    const rhi::SubmissionReceipt& receipt,
                                    std::uint64_t resource_id, std::uint32_t expected_generation,
                                    std::string_view frame_id,
                                    std::string_view buffer_id = {});

/// Emits `buffer_fence_completed` for a resource referenced by `receipt` ONLY when the adopted
/// `device` confirms `device.submission_complete(receipt.submission_id)` is true and the
/// resource generation matches. Returns false and writes nothing otherwise.
bool record_submission_resource_completed(RendererTraceRecorder& recorder,
                                          const rhi::Device& device,
                                          const rhi::SubmissionReceipt& receipt,
                                          std::uint64_t resource_id,
                                          std::uint32_t expected_generation,
                                          std::string_view buffer_id = {});

/// Emits `buffer_reclaimed` for a resource referenced by `receipt` ONLY after the adopted
/// `device` confirms `device.submission_complete(receipt.submission_id)` is true and the
/// resource generation matches. Returns false and writes nothing otherwise.
bool record_submission_resource_reclaimed(RendererTraceRecorder& recorder,
                                          const rhi::Device& device,
                                          const rhi::SubmissionReceipt& receipt,
                                          std::uint64_t resource_id,
                                          std::uint32_t expected_generation,
                                          std::string_view buffer_id = {});

} // namespace project6::rage_runtime

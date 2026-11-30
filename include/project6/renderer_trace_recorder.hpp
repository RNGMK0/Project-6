#pragma once

#include <cstdint>
#include <ostream>
#include <string>
#include <string_view>

namespace project6::rage_runtime {

// A queue fence value as the cooperative host observed it. Values on different
// queues are separate timelines; the validator never compares them directly.
struct RendererTraceFence {
    std::string queue_id;
    std::uint64_t value = 0;
};

struct RendererTraceRecorderOptions {
    std::string session_id{"warp-authored"};
    std::string origin_id{"warp-authored-buffer-lifecycle"};
    std::string capture_run_id{"capture-warp-authored-0001"};
    std::string build_id{"sha256:unavailable-authored-fixture"};
    std::string source{"windows-cooperative-host:warp-authored-fixture"};
    std::string origin_kind{"authored_fixture"};
};

// Writes `project6.renderer_trace.v1` JSON Lines from cooperative observations.
//
// The recorder owns no GPU state and never invents a fence. The host supplies
// values it actually observed: `Device::copy_fence_observation()` for the native
// upload, `Device::current_fence()` for a use, and `Device::completed_fence()`
// after a wait for completion evidence. Release and reclamation are separate
// calls on purpose: `buffer_release_requested` is the retirement callback,
// `buffer_reclaimed` is emitted only after the fence has been seen complete.
class RendererTraceRecorder {
public:
    RendererTraceRecorder(std::ostream& out, RendererTraceRecorderOptions options = {});

    void buffer_created(std::string_view buffer_id, std::uint32_t generation, std::uint64_t resource,
                        std::uint64_t backing, std::uint64_t gpu_address, std::string_view call_rva);

    void buffer_upload(std::string_view buffer_id, std::uint32_t generation, std::string_view queue_id,
                       std::string_view queue_kind, const RendererTraceFence& fence,
                       std::string_view submission_id, std::string_view direction = "cpu_to_gpu");

    void buffer_synchronize(std::string_view buffer_id, std::uint32_t generation,
                            std::string_view from_queue_id, std::string_view to_queue_id,
                            const RendererTraceFence& signal_fence,
                            const RendererTraceFence& wait_fence);

    // A wait the host actually performed, kept separate from the submission that
    // produced the fence. A CPU wait that observed a queue fence complete is
    // completion evidence for that queue; it is not a new submission.
    void buffer_wait_observed(std::string_view buffer_id, std::uint32_t generation,
                              std::string_view wait_kind, const RendererTraceFence& fence);

    // A guest GPU address lookup resolved to the native buffer. Resolution is
    // not a native bind: emit `buffer_bind` only when a Project 6 bind is seen.
    void buffer_address_resolved(std::string_view buffer_id, std::uint32_t generation,
                                 std::uint64_t gpu_address, std::string_view queue_id);

    // A GPU readback of the buffer. It is a GPU read use, but it is not a bind.
    void buffer_readback(std::string_view buffer_id, std::uint32_t generation,
                         std::string_view queue_id, std::string_view queue_kind,
                         const RendererTraceFence& fence, std::size_t bytes);

    void buffer_bind(std::string_view buffer_id, std::uint32_t generation, std::string_view queue_id,
                     std::string_view queue_kind, std::string_view command_list_id,
                     std::string_view frame_id, std::string_view submission_id);

    void buffer_last_use(std::string_view buffer_id, std::uint32_t generation, std::string_view queue_id,
                         const RendererTraceFence& fence, std::string_view submission_id);

    // Completion evidence for one queue timeline. Emit it when the host has
    // actually observed that queue reach the recorded value.
    void buffer_fence_completed(std::string_view buffer_id, std::uint32_t generation,
                                const RendererTraceFence& fence);

    void buffer_release_requested(std::string_view buffer_id, std::uint32_t generation,
                                  std::string_view call_rva, std::string_view reason);

    void buffer_reclaimed(std::string_view buffer_id, std::uint32_t generation,
                          const RendererTraceFence& fence);

    // A real `ExecuteCommandLists` submission. `fence` must be the value the queue actually
    // signalled. `draw` and `present` are separate events and are not implied by this one. An empty
    // `session_id` uses the recorder's configured session. `device_luid` records the native device
    // identity when non-zero.
    void command_list_submitted(std::string_view session_id, std::string_view submission_id,
                                std::string_view frame_id, std::string_view queue_id,
                                std::string_view queue_kind, std::string_view command_list_id,
                                const RendererTraceFence& fence, std::uint64_t device_luid = 0ULL);

    // An engine-originated draw recorded on `command_list_id` that consumed a Project 6 resource.
    void draw(std::string_view session_id, std::string_view submission_id,
              std::string_view frame_id, std::string_view queue_id,
              std::string_view command_list_id, std::string_view draw_id,
              std::uint32_t vertex_or_index_count, std::uint32_t instance_count, bool indexed,
              std::uint64_t pso_ptr = 0ULL, std::string_view buffer_id = {});

    // A real presentation call matching `frame_id` and `submission_id`. `render_path` explicitly
    // separates Project 6-bound frames from untouched XCL-only frames.
    void present(std::string_view session_id, std::string_view submission_id,
                 std::string_view frame_id, std::string_view queue_id,
                 std::string_view present_status, std::int32_t original_hresult,
                 std::string_view present_id = {},
                 std::string_view render_path = "project6_bound_frame");

    [[nodiscard]] std::uint64_t next_seq() const noexcept { return next_seq_; }
    void flush();

private:
    std::string key_fields(std::string_view buffer_id, std::uint32_t generation) const;
    static std::string fence_json(const RendererTraceFence& fence);
    void event(std::string_view type, const std::string& fields);

    std::ostream& out_;
    RendererTraceRecorderOptions options_;
    std::uint64_t next_seq_ = 10ULL;
};

} // namespace project6::rage_runtime

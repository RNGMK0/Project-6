#include "project6/renderer_trace_recorder.hpp"

#include <ctime>

namespace project6::rage_runtime {
namespace {

std::string escape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (const char ch : text) {
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default: out += ch; break;
        }
    }
    return out;
}

std::string quoted(std::string_view text) { return "\"" + escape(text) + "\""; }

std::string utc_now() {
    const std::time_t now = std::time(nullptr);
    std::tm utc{};
#if defined(_WIN32)
    gmtime_s(&utc, &now);
#else
    gmtime_r(&now, &utc);
#endif
    char buffer[32]{};
    std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &utc);
    return std::string(buffer);
}

} // namespace

RendererTraceRecorder::RendererTraceRecorder(std::ostream& out, RendererTraceRecorderOptions options)
    : out_(out), options_(std::move(options)) {
    out_ << "{\"type\":\"trace_header\",\"schema\":\"project6.renderer_trace.v1\""
         << ",\"origin_kind\":" << quoted(options_.origin_kind)
         << ",\"origin_id\":" << quoted(options_.origin_id)
         << ",\"producer\":\"project6-cooperative-recorder\""
         << ",\"created_utc\":" << quoted(utc_now())
         << ",\"capture_run_id\":" << quoted(options_.capture_run_id)
         << ",\"build_id\":" << quoted(options_.build_id)
         << ",\"source\":" << quoted(options_.source) << "}\n";
}

std::string RendererTraceRecorder::key_fields(std::string_view buffer_id, std::uint32_t generation) const {
    return ",\"session_id\":" + quoted(options_.session_id) +
           ",\"buffer_id\":" + quoted(buffer_id) +
           ",\"generation\":" + std::to_string(generation);
}

std::string RendererTraceRecorder::fence_json(const RendererTraceFence& fence) {
    return "{\"queue_id\":" + quoted(fence.queue_id) + ",\"value\":" + std::to_string(fence.value) + "}";
}

void RendererTraceRecorder::event(std::string_view type, const std::string& fields) {
    out_ << "{\"type\":" << quoted(type) << ",\"seq\":" << next_seq_++ << fields << "}\n";
}

void RendererTraceRecorder::buffer_created(std::string_view buffer_id, std::uint32_t generation,
                                           std::uint64_t resource, std::uint64_t backing,
                                           std::uint64_t gpu_address, std::string_view call_rva) {
    event("buffer_created", key_fields(buffer_id, generation) +
                                ",\"resource\":" + std::to_string(resource) +
                                ",\"backing\":" + std::to_string(backing) +
                                ",\"gpu_address\":" + std::to_string(gpu_address) +
                                ",\"call_rva\":" + quoted(call_rva));
}

void RendererTraceRecorder::buffer_upload(std::string_view buffer_id, std::uint32_t generation,
                                          std::string_view queue_id, std::string_view queue_kind,
                                          const RendererTraceFence& fence, std::string_view submission_id,
                                          std::string_view direction) {
    event("buffer_upload", key_fields(buffer_id, generation) +
                               ",\"queue_id\":" + quoted(queue_id) +
                               ",\"queue_kind\":" + quoted(queue_kind) +
                               ",\"submission_id\":" + quoted(submission_id) +
                               ",\"direction\":" + quoted(direction) +
                               ",\"fence\":" + fence_json(fence));
}

void RendererTraceRecorder::buffer_synchronize(std::string_view buffer_id, std::uint32_t generation,
                                               std::string_view from_queue_id, std::string_view to_queue_id,
                                               const RendererTraceFence& signal_fence,
                                               const RendererTraceFence& wait_fence) {
    event("buffer_synchronize", key_fields(buffer_id, generation) +
                                    ",\"from_queue_id\":" + quoted(from_queue_id) +
                                    ",\"to_queue_id\":" + quoted(to_queue_id) +
                                    ",\"signal_fence\":" + fence_json(signal_fence) +
                                    ",\"wait_fence\":" + fence_json(wait_fence));
}

void RendererTraceRecorder::buffer_wait_observed(std::string_view buffer_id, std::uint32_t generation,
                                                 std::string_view wait_kind,
                                                 const RendererTraceFence& fence) {
    event("buffer_wait_observed", key_fields(buffer_id, generation) +
                                     ",\"wait_kind\":" + quoted(wait_kind) +
                                     ",\"queue_id\":" + quoted(fence.queue_id) +
                                     ",\"fence\":" + fence_json(fence));
}

void RendererTraceRecorder::buffer_address_resolved(std::string_view buffer_id, std::uint32_t generation,
                                                    std::uint64_t gpu_address, std::string_view queue_id) {
    event("buffer_resolve", key_fields(buffer_id, generation) +
                                ",\"gpu_address\":" + std::to_string(gpu_address) +
                                ",\"queue_id\":" + quoted(queue_id));
}

void RendererTraceRecorder::buffer_readback(std::string_view buffer_id, std::uint32_t generation,
                                            std::string_view queue_id, std::string_view queue_kind,
                                            const RendererTraceFence& fence, std::size_t bytes) {
    event("buffer_readback", key_fields(buffer_id, generation) +
                                 ",\"queue_id\":" + quoted(queue_id) +
                                 ",\"queue_kind\":" + quoted(queue_kind) +
                                 ",\"direction\":\"gpu_to_cpu\"" +
                                 ",\"bytes\":" + std::to_string(bytes) +
                                 ",\"fence\":" + fence_json(fence));
}

void RendererTraceRecorder::buffer_bind(std::string_view buffer_id, std::uint32_t generation,
                                        std::string_view queue_id, std::string_view queue_kind,
                                        std::string_view command_list_id, std::string_view frame_id,
                                        std::string_view submission_id) {
    event("buffer_bind", key_fields(buffer_id, generation) +
                             ",\"queue_id\":" + quoted(queue_id) +
                             ",\"queue_kind\":" + quoted(queue_kind) +
                             ",\"command_list_id\":" + quoted(command_list_id) +
                             ",\"frame_id\":" + quoted(frame_id) +
                             ",\"submission_id\":" + quoted(submission_id) +
                             ",\"access\":\"read\"");
}

void RendererTraceRecorder::buffer_last_use(std::string_view buffer_id, std::uint32_t generation,
                                            std::string_view queue_id, const RendererTraceFence& fence,
                                            std::string_view submission_id) {
    event("buffer_last_use", key_fields(buffer_id, generation) +
                                 ",\"queue_id\":" + quoted(queue_id) +
                                 ",\"submission_id\":" + quoted(submission_id) +
                                 ",\"fence\":" + fence_json(fence));
}

void RendererTraceRecorder::buffer_fence_completed(std::string_view buffer_id, std::uint32_t generation,
                                                   const RendererTraceFence& fence) {
    event("buffer_fence_completed", key_fields(buffer_id, generation) +
                                        ",\"fence\":" + fence_json(fence));
}

void RendererTraceRecorder::buffer_release_requested(std::string_view buffer_id, std::uint32_t generation,
                                                     std::string_view call_rva, std::string_view reason) {
    event("buffer_release_requested", key_fields(buffer_id, generation) +
                                          ",\"call_rva\":" + quoted(call_rva) +
                                          ",\"reason\":" + quoted(reason));
}

void RendererTraceRecorder::buffer_reclaimed(std::string_view buffer_id, std::uint32_t generation,
                                             const RendererTraceFence& fence) {
    event("buffer_reclaimed", key_fields(buffer_id, generation) +
                                  ",\"kind\":\"fence\",\"fence\":" + fence_json(fence));
}

void RendererTraceRecorder::command_list_submitted(
    std::string_view session_id, std::string_view submission_id, std::string_view frame_id,
    std::string_view queue_id, std::string_view queue_kind, std::string_view command_list_id,
    const RendererTraceFence& fence, std::uint64_t device_luid) {
    const std::string_view session = session_id.empty() ? std::string_view(options_.session_id) : session_id;
    std::string fields = ",\"session_id\":" + quoted(session) +
                         ",\"submission_id\":" + quoted(submission_id) +
                         ",\"frame_id\":" + quoted(frame_id) +
                         ",\"queue_id\":" + quoted(queue_id) +
                         ",\"queue_kind\":" + quoted(queue_kind) +
                         ",\"command_list_id\":" + quoted(command_list_id) +
                         ",\"fence\":" + fence_json(fence);
    if (device_luid != 0ULL) {
        fields += ",\"device_luid\":" + std::to_string(device_luid);
    }
    event("command_list_submitted", fields);
}

void RendererTraceRecorder::draw(std::string_view session_id, std::string_view submission_id,
                                 std::string_view frame_id, std::string_view queue_id,
                                 std::string_view command_list_id, std::string_view draw_id,
                                 std::uint32_t vertex_or_index_count, std::uint32_t instance_count,
                                 bool indexed, std::uint64_t pso_ptr, std::string_view buffer_id) {
    const std::string_view session =
        session_id.empty() ? std::string_view(options_.session_id) : session_id;
    std::string fields = ",\"session_id\":" + quoted(session) +
                         ",\"submission_id\":" + quoted(submission_id) +
                         ",\"frame_id\":" + quoted(frame_id) +
                         ",\"queue_id\":" + quoted(queue_id) +
                         ",\"command_list_id\":" + quoted(command_list_id) +
                         ",\"vertex_or_index_count\":" + std::to_string(vertex_or_index_count) +
                         ",\"instance_count\":" + std::to_string(instance_count) +
                         ",\"indexed\":" + (indexed ? "true" : "false");
    if (!draw_id.empty()) {
        fields += ",\"draw_id\":" + quoted(draw_id);
    }
    if (pso_ptr != 0ULL) {
        fields += ",\"pso_ptr\":" + std::to_string(pso_ptr);
    }
    if (!buffer_id.empty()) {
        fields += ",\"buffer_id\":" + quoted(buffer_id);
    }
    event("draw", fields);
}

void RendererTraceRecorder::present(std::string_view session_id, std::string_view submission_id,
                                    std::string_view frame_id, std::string_view queue_id,
                                    std::string_view present_status, std::int32_t original_hresult,
                                    std::string_view present_id, std::string_view render_path) {
    const std::string_view session =
        session_id.empty() ? std::string_view(options_.session_id) : session_id;
    std::string fields = ",\"session_id\":" + quoted(session) +
                         ",\"submission_id\":" + quoted(submission_id) +
                         ",\"frame_id\":" + quoted(frame_id) +
                         ",\"queue_id\":" + quoted(queue_id) +
                         ",\"present_status\":" + quoted(present_status) +
                         ",\"original_hresult\":" + std::to_string(original_hresult);
    if (!present_id.empty()) {
        fields += ",\"present_id\":" + quoted(present_id);
    }
    if (!render_path.empty()) {
        fields += ",\"render_path\":" + quoted(render_path);
    }
    event("present", fields);
}

void RendererTraceRecorder::flush() { out_.flush(); }

} // namespace project6::rage_runtime

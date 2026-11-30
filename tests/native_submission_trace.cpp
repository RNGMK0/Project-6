// Emits a real backend submission receipt and buffer lifecycle through the shared recorder so
// the offline validator consumes the same evidence a cooperative host publishes. Origin is
// explicitly an authored fixture: no game event, draw or present is claimed.

#include "project6/native_submission_trace.hpp"

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;
using project6::rage_runtime::is_valid_submission_receipt;
using project6::rage_runtime::native_buffer_trace_id;
using project6::rage_runtime::record_submission;
using project6::rage_runtime::record_submission_resource_completed;
using project6::rage_runtime::record_submission_resource_reclaimed;
using project6::rage_runtime::record_submission_resource_use;
using project6::rage_runtime::RendererTraceFence;
using project6::rage_runtime::RendererTraceRecorder;
using project6::rage_runtime::RendererTraceRecorderOptions;
using project6::rhi::Adapter;
using project6::rhi::Device;
using project6::rhi::DeviceOptions;
using project6::rhi::ExternalDeviceContract;
using project6::rhi::SubmissionReceipt;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

struct External {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> direct;
    ComPtr<ID3D12CommandQueue> copy;

    External() {
        ComPtr<IDXGIFactory4> factory;
        require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()))),
                "CreateDXGIFactory1 failed");
        ComPtr<IDXGIAdapter1> adapter;
        require(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(adapter.GetAddressOf()))),
                "EnumWarpAdapter failed");
        require(SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0,
                                            IID_PPV_ARGS(device.GetAddressOf()))),
                "D3D12CreateDevice failed");
        direct = make_queue(D3D12_COMMAND_LIST_TYPE_DIRECT);
        copy = make_queue(D3D12_COMMAND_LIST_TYPE_COPY);
    }

    ComPtr<ID3D12CommandQueue> make_queue(D3D12_COMMAND_LIST_TYPE type) {
        D3D12_COMMAND_QUEUE_DESC desc{};
        desc.Type = type;
        ComPtr<ID3D12CommandQueue> queue;
        require(SUCCEEDED(device->CreateCommandQueue(&desc, IID_PPV_ARGS(queue.GetAddressOf()))),
                "CreateCommandQueue failed");
        return queue;
    }
};

ComPtr<ID3D12RootSignature> make_srv_root_signature(ID3D12Device& device) {
    D3D12_ROOT_PARAMETER parameter{};
    parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    parameter.Descriptor.ShaderRegister = 0;
    parameter.Descriptor.RegisterSpace = 0;
    parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.NumParameters = 1;
    desc.pParameters = &parameter;
    desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

    ComPtr<ID3DBlob> blob;
    ComPtr<ID3DBlob> error;
    require(SUCCEEDED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0,
                                                  blob.GetAddressOf(), error.GetAddressOf())),
            "D3D12SerializeRootSignature failed");
    ComPtr<ID3D12RootSignature> root;
    require(SUCCEEDED(device.CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                                 IID_PPV_ARGS(root.GetAddressOf()))),
            "CreateRootSignature failed");
    return root;
}

void test_negative_receipt_rejections(const Device& device, const SubmissionReceipt& valid_receipt) {
    std::ostringstream sink;
    RendererTraceRecorderOptions options;
    options.session_id = "negative-receipt-check";
    RendererTraceRecorder recorder(sink, options);
    const std::uint64_t start_seq = recorder.next_seq();

    // 1. Recording-only (unsubmitted) receipt must be rejected.
    SubmissionReceipt unsubmitted = valid_receipt;
    unsubmitted.submitted = false;
    require(!is_valid_submission_receipt(unsubmitted), "Unsubmitted receipt should be invalid");
    require(!record_submission(recorder, unsubmitted, "frame-bad"),
            "Unsubmitted receipt must not emit command_list_submitted");

    // 2. Unrecorded receipt, zero fence, zero command list, zero device LUID.
    SubmissionReceipt not_recorded = valid_receipt;
    not_recorded.recorded = false;
    require(!record_submission(recorder, not_recorded, "frame-bad"),
            "Unrecorded receipt must be rejected");

    SubmissionReceipt zero_fence = valid_receipt;
    zero_fence.fence_value = 0ULL;
    require(!record_submission(recorder, zero_fence, "frame-bad"),
            "Zero-fence receipt must be rejected");

    SubmissionReceipt zero_list = valid_receipt;
    zero_list.command_list_id = 0ULL;
    require(!record_submission(recorder, zero_list, "frame-bad"),
            "Zero-command-list receipt must be rejected");

    SubmissionReceipt zero_luid = valid_receipt;
    zero_luid.device_luid = 0ULL;
    require(!record_submission(recorder, zero_luid, "frame-bad"),
            "Zero-device-LUID receipt must be rejected");

    // 3. Incorrect queue kind / empty queue identity.
    SubmissionReceipt bad_queue_kind = valid_receipt;
    bad_queue_kind.queue_type = "DIRECT";
    require(!record_submission(recorder, bad_queue_kind, "frame-bad"),
            "Non-canonical queue kind must be rejected");

    SubmissionReceipt unknown_queue_kind = valid_receipt;
    unknown_queue_kind.queue_type = "video";
    require(!record_submission(recorder, unknown_queue_kind, "frame-bad"),
            "Unknown queue kind must be rejected");

    SubmissionReceipt empty_queue_id = valid_receipt;
    empty_queue_id.queue_identity.clear();
    require(!record_submission(recorder, empty_queue_id, "frame-bad"),
            "Empty queue identity must be rejected");

    // 4. Stale / mismatched resource generation and unknown resource id.
    require(!valid_receipt.resources.empty(), "Valid receipt must list bound resources");
    const auto& ref = valid_receipt.resources.front();
    require(!record_submission_resource_use(recorder, valid_receipt, ref.resource_id,
                                            ref.generation + 1U, "frame-bad"),
            "Stale resource generation must be rejected for bind/last_use");
    require(!record_submission_resource_completed(recorder, device, valid_receipt, ref.resource_id,
                                                  ref.generation + 1U),
            "Stale resource generation must be rejected for completion");
    require(!record_submission_resource_reclaimed(recorder, device, valid_receipt, ref.resource_id,
                                                  ref.generation + 1U),
            "Stale resource generation must be rejected for reclamation");
    require(!record_submission_resource_use(recorder, valid_receipt, ref.resource_id + 9999ULL,
                                            ref.generation, "frame-bad"),
            "Unreferenced resource id must be rejected");

    // 5. Foreign device LUID / uncompleted submission id must be rejected for completion/reclaim.
    SubmissionReceipt foreign_luid = valid_receipt;
    foreign_luid.device_luid ^= 1ULL;
    require(!record_submission_resource_completed(recorder, device, foreign_luid, ref.resource_id,
                                                  ref.generation),
            "Foreign device LUID must be rejected for completion");

    SubmissionReceipt unknown_submission = valid_receipt;
    unknown_submission.submission_id += 1000ULL;
    require(!record_submission_resource_completed(recorder, device, unknown_submission,
                                                  ref.resource_id, ref.generation),
            "Unknown/incomplete submission id must be rejected for completion");
    require(!record_submission_resource_reclaimed(recorder, device, unknown_submission,
                                                  ref.resource_id, ref.generation),
            "Unknown/incomplete submission id must be rejected for reclamation");

    require(recorder.next_seq() == start_seq,
            "Rejected receipt calls must not emit any trace events");
}

int run(const char* output_path) {
    External external;
    DeviceOptions options;
    options.enable_pipeline_cache = false;
    auto device = Device::adopt(
        Adapter::Warp,
        ExternalDeviceContract{external.device.Get(), external.direct.Get(), external.copy.Get(),
                               false},
        options);

    auto buffer = device.create_buffer(1024);
    std::vector<std::byte> bytes(1024, std::byte{0x42});
    device.enqueue_upload(buffer, 0, bytes);
    const auto sync_after_upload = device.queue_sync_stats();
    require(sync_after_upload.copy_submitted > 0ULL,
            "Async COPY upload must submit a real COPY fence");

    ComPtr<ID3D12CommandAllocator> allocator;
    require(SUCCEEDED(external.device->CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(allocator.GetAddressOf()))),
            "CreateCommandAllocator failed");
    ComPtr<ID3D12GraphicsCommandList> list;
    require(SUCCEEDED(external.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                         allocator.Get(), nullptr,
                                                         IID_PPV_ARGS(list.GetAddressOf()))),
            "CreateCommandList failed");
    auto root = make_srv_root_signature(*external.device.Get());
    list->SetGraphicsRootSignature(root.Get());

    auto recording = device.create_external_recording(*list.Get());
    const auto bind_record = recording.bind_buffer_srv(buffer, 0);
    require(bind_record.recorded && bind_record.resource_id != 0ULL && bind_record.generation > 0U,
            "Recorded bind must carry real resource id and generation");
    require(SUCCEEDED(list->Close()), "Close command list failed");
    const auto receipt = recording.submit();
    require(is_valid_submission_receipt(receipt), "Submitted receipt must be valid");
    require(receipt.resources.size() == 1U &&
                receipt.resources[0].resource_id == bind_record.resource_id &&
                receipt.resources[0].generation == bind_record.generation,
            "Submission receipt must preserve resource id and generation");

    const auto sync_after_submit = device.queue_sync_stats();
    device.wait_fence(receipt.fence_value);
    require(device.submission_complete(receipt.submission_id),
            "Submission must report complete after waiting on its fence");

    test_negative_receipt_rejections(device, receipt);

    std::ofstream out(output_path, std::ios::binary | std::ios::trunc);
    require(out.is_open(), "Could not open the trace output path");
    RendererTraceRecorderOptions recorder_options;
    recorder_options.session_id = "native-adoption-fixture";
    recorder_options.origin_id = "native-device-adoption-submission";
    recorder_options.capture_run_id = "native-adoption-submission-0001";
    recorder_options.origin_kind = "authored_fixture";
    recorder_options.source = "project6-native-backend:adopted-warp-device";
    RendererTraceRecorder recorder(out, recorder_options);

    const std::string buf_id = native_buffer_trace_id(bind_record.resource_id);
    const std::string frame_id = "frame-adoption-1";
    const RendererTraceFence copy_fence{"copy-0", sync_after_upload.copy_submitted};

    recorder.buffer_created(buf_id, bind_record.generation, bind_record.resource_id, 0x1000ULL,
                            bind_record.gpu_address, "0x006dd8b");
    recorder.buffer_upload(buf_id, bind_record.generation, "copy-0", "copy", copy_fence,
                           "copy-sub-1");
    if (sync_after_submit.direct_waits_on_copy > 0ULL &&
        sync_after_submit.last_direct_wait_value >= copy_fence.value) {
        recorder.buffer_synchronize(
            buf_id, bind_record.generation, "copy-0", receipt.queue_identity, copy_fence,
            RendererTraceFence{receipt.queue_identity, receipt.fence_value});
        device.wait_copy_fence(copy_fence.value);
        recorder.buffer_fence_completed(buf_id, bind_record.generation, copy_fence);
    } else {
        device.wait_copy_fence(copy_fence.value);
        recorder.buffer_wait_observed(buf_id, bind_record.generation, "cpu_wait", copy_fence);
    }

    require(record_submission(recorder, receipt, frame_id),
            "A real submission receipt was not recorded");
    require(record_submission_resource_use(recorder, receipt, bind_record.resource_id,
                                           bind_record.generation, frame_id, buf_id),
            "Bound resource use was not recorded");
    require(record_submission_resource_completed(recorder, device, receipt,
                                                 bind_record.resource_id, bind_record.generation,
                                                 buf_id),
            "Completed resource fence was not recorded");
    recorder.buffer_release_requested(buf_id, bind_record.generation, "0x006dd8b",
                                      "fixture_release");
    require(record_submission_resource_reclaimed(recorder, device, receipt,
                                                 bind_record.resource_id, bind_record.generation,
                                                 buf_id),
            "Reclaimed resource fence was not recorded");
    recorder.flush();
    out.close();

    std::cout << "submission receipt recorded: id=" << receipt.submission_id
              << " luid=" << receipt.device_luid << " fence=" << receipt.fence_value
              << " resource=" << bind_record.resource_id << " gen=" << bind_record.generation
              << '\n';
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: p6_native_submission_trace_test <output.jsonl>\n";
        return 2;
    }
    try {
        return run(argv[1]);
    } catch (const std::exception& error) {
        std::cerr << "native submission trace failed: " << error.what() << '\n';
        return 1;
    }
}

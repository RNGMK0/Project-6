#include "project6/rhi.hpp"

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;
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
        require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()))), "CreateDXGIFactory1 failed");
        ComPtr<IDXGIAdapter1> adapter;
        require(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(adapter.GetAddressOf()))), "EnumWarpAdapter failed");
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

    ExternalDeviceContract contract() const {
        return ExternalDeviceContract{device.Get(), direct.Get(), copy.Get(), true};
    }
};

DeviceOptions test_options() {
    DeviceOptions options;
    options.enable_pipeline_cache = false;
    return options;
}

ComPtr<ID3D12RootSignature> make_root_signature(ID3D12Device& device) {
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

struct OpenList {
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12RootSignature> root;

    explicit OpenList(ID3D12Device& device) {
        require(SUCCEEDED(device.CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                        IID_PPV_ARGS(allocator.GetAddressOf()))),
                "CreateCommandAllocator failed");
        require(SUCCEEDED(device.CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(),
                                                   nullptr, IID_PPV_ARGS(list.GetAddressOf()))),
                "CreateCommandList failed");
        root = make_root_signature(device);
        list->SetGraphicsRootSignature(root.Get());
    }

    void close() {
        require(SUCCEEDED(list->Close()), "Close command list failed");
    }
};

void test_recorded_bind_and_receipt() {
    External external;
    auto device = Device::adopt(Adapter::Warp, external.contract(), test_options());

    auto buffer = device.create_buffer(4096);
    std::vector<std::byte> source(4096);
    for (std::size_t i = 0; i < source.size(); ++i) {
        source[i] = static_cast<std::byte>((i * 13U) & 0xFFU);
    }
    device.upload(buffer, 0, source);

    OpenList commands(*external.device.Get());
    auto recording = device.create_external_recording(*commands.list.Get());
    require(recording.command_list_id() != 0, "Recording has no command list id");
    const auto recorded = recording.bind_buffer_srv(buffer, 0);
    require(recorded.recorded, "Record receipt is not marked recorded");
    require(recorded.resource_id == buffer.resource_id(), "Record receipt resource id mismatch");
    require(recorded.generation == buffer.generation(), "Record receipt generation mismatch");
    require(recorded.gpu_address != 0, "Record receipt has no GPU virtual address");
    require(recorded.bytes == 4096, "Record receipt byte extent mismatch");
    require(!recording.submitted(), "Recording reports submitted before submit");

    // Recording is not submission evidence.
    require(device.last_submission_receipt().submission_id == 0,
            "A recorded operation produced a submission receipt");

    commands.close();
    const SubmissionReceipt receipt = recording.submit();
    require(receipt.submitted && receipt.recorded, "Submission receipt flags are incomplete");
    require(receipt.submission_id != 0, "Submission receipt has no id");
    require(receipt.fence_value != 0, "Submission receipt has no fence value");
    require(receipt.queue_type == "direct", "Submission receipt queue type is wrong");
    require(receipt.queue_identity == "direct-0", "Submission receipt queue identity is wrong");
    require(receipt.command_list_id == recorded.command_list_id, "Submission list id mismatch");
    require(receipt.device_luid == device.adapter_info().luid, "Submission LUID mismatch");
    require(receipt.resources.size() == 1U, "Submission receipt resources are incomplete");
    require(receipt.resources[0].resource_id == buffer.resource_id(),
            "Submission receipt resource id mismatch");

    const auto latest = device.last_submission_receipt();
    require(latest.submission_id == receipt.submission_id, "Last submission receipt was not updated");
    device.wait_fence(receipt.fence_value);
    require(device.submission_complete(receipt.submission_id),
            "Submission was not observed complete after its fence");
    require(device.external_submission_count() == 1U, "External submission counter is wrong");
}

void test_released_buffer_survives_submission() {
    External external;
    auto device = Device::adopt(Adapter::Warp, external.contract(), test_options());
    SubmissionReceipt receipt{};
    {
        // The Buffer (and every caller reference) dies before the GPU work completes.
        auto buffer = device.create_buffer(2048);
        std::vector<std::byte> source(2048, std::byte{0x77});
        device.upload(buffer, 0, source);
        OpenList commands(*external.device.Get());
        auto recording = device.create_external_recording(*commands.list.Get());
        (void)recording.bind_buffer_srv(buffer, 0);
        commands.close();
        receipt = recording.submit();
    }
    device.wait_fence(receipt.fence_value);
    require(device.submission_complete(receipt.submission_id),
            "Released buffer submission did not complete");
}

void test_copy_upload_dependencies_before_direct_bind() {
    External external;
    auto device = Device::adopt(Adapter::Warp, external.contract(), test_options());
    auto buffer = device.create_buffer(12U * 1024U * 1024U);
    std::vector<std::byte> source(12U * 1024U * 1024U);
    for (std::size_t i = 0; i < source.size(); ++i) {
        source[i] = static_cast<std::byte>((i * 29U) & 0xFFU);
    }
    // Asynchronous COPY-queue upload: at this point the data is not guaranteed to be in the buffer.
    device.enqueue_upload(buffer, 0, source);
    const auto before = device.queue_sync_stats();
    require(before.copy_submitted > 0, "Asynchronous upload did not submit COPY work");

    OpenList commands(*external.device.Get());
    auto recording = device.create_external_recording(*commands.list.Get());
    (void)recording.bind_buffer_srv(buffer, 0);
    commands.close();
    const auto receipt = recording.submit();

    const auto after = device.queue_sync_stats();
    const bool waited = after.direct_waits_on_copy > before.direct_waits_on_copy;
    const bool copy_already_complete = before.copy_completed >= before.copy_submitted;
    std::cout << "copy dependency: inserted=" << waited
              << " copy_submitted=" << after.copy_submitted
              << " copy_completed=" << after.copy_completed << '\n';
    require(waited || copy_already_complete,
            "DIRECT submission neither waited on nor observed completion of the COPY upload");
    if (waited) {
        require(after.last_direct_wait_value != 0,
                "DIRECT queue wait has no observed COPY fence value");
        require(after.last_direct_wait_value <= after.copy_submitted,
                "DIRECT queue waited on a COPY fence that was never submitted");
    }

    device.wait_fence(receipt.fence_value);
    require(device.submission_complete(receipt.submission_id),
            "Dependent DIRECT submission did not complete");
    require(device.readback(buffer, 0, source.size()) == source,
            "DIRECT bind observed incomplete COPY upload data");
}

void test_rejects_invalid_operations() {
    External external;
    auto device = Device::adopt(Adapter::Warp, external.contract(), test_options());
    auto buffer = device.create_buffer(1024);
    std::vector<std::byte> bytes(1024, std::byte{0x11});
    device.upload(buffer, 0, bytes);

    OpenList commands(*external.device.Get());
    auto recording = device.create_external_recording(*commands.list.Get());

    bool rejected = false;
    try {
        (void)recording.bind_buffer_srv(buffer, 64);
    } catch (const std::out_of_range&) {
        rejected = true;
    }
    require(rejected, "Recording accepted a root parameter index at the D3D12 maximum");

    rejected = false;
    try {
        (void)recording.bind_buffer_cbv(buffer, 0, 1);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    require(rejected, "Recording accepted a misaligned CBV offset");

    rejected = false;
    try {
        (void)recording.bind_buffer_uav(buffer, 0, 1024);
    } catch (const std::out_of_range&) {
        rejected = true;
    }
    require(rejected, "Recording accepted an out-of-bounds buffer range");

    commands.close();
    const auto receipt = recording.submit();
    rejected = false;
    try {
        (void)recording.submit();
    } catch (const std::logic_error&) {
        rejected = true;
    }
    require(rejected, "Recording accepted a second submission");
    device.wait_fence(receipt.fence_value);

    // An abandoned recording holds no protection and refuses submission.
    OpenList abandoned(*external.device.Get());
    auto abandoned_recording = device.create_external_recording(*abandoned.list.Get());
    (void)abandoned_recording.bind_buffer_srv(buffer, 0);
    abandoned_recording.abandon();
    rejected = false;
    try {
        (void)abandoned_recording.submit();
    } catch (const std::logic_error&) {
        rejected = true;
    }
    require(rejected, "Abandoned recording was submittable");
}

void test_rejects_foreign_list() {
    External first;
    External second;
    auto device = Device::adopt(Adapter::Warp, first.contract(), test_options());
    OpenList foreign(*second.device.Get());
    bool rejected = false;
    try {
        (void)device.create_external_recording(*foreign.list.Get());
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    if (first.device.Get() == second.device.Get()) {
        // WARP reuses one device object, so the list is not genuinely foreign. Do not fake it.
        require(!rejected, "A same-device list was rejected as foreign");
        std::cout << "foreign command-list check skipped: runtime reused the same WARP device\n";
        return;
    }
    require(rejected, "Recording accepted a command list from another D3D12 device");
}

} // namespace

int main() {
    try {
        test_recorded_bind_and_receipt();
        test_released_buffer_survives_submission();
        test_copy_upload_dependencies_before_direct_bind();
        test_rejects_invalid_operations();
        test_rejects_foreign_list();
        std::cout << "external command-list recording: passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "external command-list recording failed: " << error.what() << '\n';
        return 1;
    }
}

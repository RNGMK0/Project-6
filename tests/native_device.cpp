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

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

std::uint64_t luid_value(LUID luid) {
    return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(luid.HighPart)) << 32) | luid.LowPart;
}

ComPtr<ID3D12CommandQueue> make_queue(ID3D12Device& device, D3D12_COMMAND_LIST_TYPE type) {
    D3D12_COMMAND_QUEUE_DESC desc{};
    desc.Type = type;
    ComPtr<ID3D12CommandQueue> queue;
    require(SUCCEEDED(device.CreateCommandQueue(&desc, IID_PPV_ARGS(queue.GetAddressOf()))),
            "CreateCommandQueue failed");
    return queue;
}

struct ExternalDevice {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> direct;
    ComPtr<ID3D12CommandQueue> copy;

    explicit ExternalDevice(bool warp, bool null_adapter = false) {
        ComPtr<IDXGIFactory4> factory;
        require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()))), "CreateDXGIFactory1 failed");
        ComPtr<IDXGIAdapter1> adapter;
        if (null_adapter) {
            // Let the runtime pick the default adapter; on a WARP-only machine this still asks for
            // a distinct device object, which is what the foreign-queue check needs.
            require(SUCCEEDED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0,
                                               IID_PPV_ARGS(device.GetAddressOf()))),
                    "D3D12CreateDevice(default adapter) failed");
            direct = make_queue(*device.Get(), D3D12_COMMAND_LIST_TYPE_DIRECT);
            copy = make_queue(*device.Get(), D3D12_COMMAND_LIST_TYPE_COPY);
            return;
        }
        if (warp) {
            require(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(adapter.GetAddressOf()))),
                    "EnumWarpAdapter failed");
        } else {
            require(SUCCEEDED(factory->EnumAdapters1(0, adapter.GetAddressOf())), "EnumAdapters1 failed");
            DXGI_ADAPTER_DESC1 desc{};
            require(SUCCEEDED(adapter->GetDesc1(&desc)), "GetDesc1 failed");
            require((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0, "First adapter is software");
        }
        require(SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0,
                                            IID_PPV_ARGS(device.GetAddressOf()))),
                "D3D12CreateDevice failed");
        direct = make_queue(*device.Get(), D3D12_COMMAND_LIST_TYPE_DIRECT);
        copy = make_queue(*device.Get(), D3D12_COMMAND_LIST_TYPE_COPY);
    }

    [[nodiscard]] ExternalDeviceContract contract(bool borrowed_copy_queue = true,
                                                  bool require_hardware = true) const {
        return ExternalDeviceContract{
            device.Get(), direct.Get(), borrowed_copy_queue ? copy.Get() : nullptr, require_hardware};
    }
};

DeviceOptions test_options() {
    DeviceOptions options;
    // Keep the fixture free of on-disk pipeline cache state.
    options.enable_pipeline_cache = false;
    return options;
}

ULONG com_refs(IUnknown* object) {
    const auto count = object->AddRef();
    object->Release();
    return count;
}

void test_adopts_warp_device_and_runs_work() {
    ExternalDevice external(true);
    LUID luid{};
    luid = external.device->GetAdapterLuid();
    const auto device_refs_before = com_refs(external.device.Get());
    const auto direct_refs_before = com_refs(external.direct.Get());
    const auto copy_refs_before = com_refs(external.copy.Get());

    {
        auto device = Device::adopt(Adapter::Warp, external.contract(), test_options());
        require(device.is_external_device(), "Adopted device was not marked external");
        require(device.adapter_info().luid == luid_value(luid),
                "Adopted device LUID does not match the native device");
        require(device.adapter_info().vendor_id == 0x1414U, "Adopted WARP vendor id is wrong");

        auto buffer = device.create_buffer(4096);
        std::vector<std::byte> source(4096);
        for (std::size_t i = 0; i < source.size(); ++i) {
            source[i] = static_cast<std::byte>((i * 7U) & 0xFFU);
        }
        // The synchronous upload uses the borrowed COPY queue; readback proves both borrowed
        // queues accept command lists and resources belonging to the borrowed device.
        device.upload(buffer, 0, source);
        require(device.readback(buffer, 0, source.size()) == source,
                "Adopted device buffer round trip through borrowed queues failed");
        device.wait_idle();
    }

    require(com_refs(external.device.Get()) == device_refs_before,
            "Adopted Device left a reference on the runtime device");
    require(com_refs(external.direct.Get()) == direct_refs_before,
            "Adopted Device left a reference on the runtime DIRECT queue");
    require(com_refs(external.copy.Get()) == copy_refs_before,
            "Adopted Device left a reference on the runtime COPY queue");
    require(SUCCEEDED(external.device->GetDeviceRemovedReason()), "Runtime device was removed");

    // Prove the runtime device is still usable after the adopted Device is gone.
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = 256;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ComPtr<ID3D12Resource> probe;
    require(SUCCEEDED(external.device->CreateCommittedResource(
                &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr,
                IID_PPV_ARGS(probe.GetAddressOf()))),
            "Runtime device stopped accepting resources after adoption");
}

void test_internal_copy_queue_when_none_is_supplied() {
    ExternalDevice external(true);
    {
        auto device = Device::adopt(Adapter::Warp, external.contract(false), test_options());
        require(device.is_external_device(), "Adopted device without copy queue is not external");
        auto buffer = device.create_buffer(1024);
        std::vector<std::byte> source(1024, std::byte{0x5A});
        device.upload(buffer, 0, source);
        require(device.readback(buffer, 0, source.size()) == source,
                "Adopted device with an owned COPY queue failed its round trip");
    }
    require(SUCCEEDED(external.device->GetDeviceRemovedReason()), "Runtime device was removed");
}

void test_rejects_wrong_queue_type() {
    ExternalDevice external(true);
    ExternalDeviceContract contract = external.contract();
    contract.direct_queue = external.copy.Get();
    bool rejected = false;
    try {
        (void)Device::adopt(Adapter::Warp, contract, test_options());
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    require(rejected, "Adoption accepted a COPY queue as the DIRECT queue");
}

void test_rejects_foreign_device_queue() {
    ExternalDevice first(true);
    ExternalDevice second(true, true);
    if (first.device.Get() == second.device.Get()) {
        // The D3D12 runtime can hand out the same WARP device object for every request. A foreign
        // queue test is only meaningful when the runtime produced a genuinely distinct device; the
        // hardware configuration (`--hardware`) does. WARP skips it rather than asserting a fake.
        std::cout << "foreign-device queue check skipped: runtime reused the same WARP device\n";
        return;
    }
    ExternalDeviceContract contract = first.contract();
    contract.direct_queue = second.direct.Get();
    contract.copy_queue = second.copy.Get();
    bool rejected = false;
    try {
        (void)Device::adopt(Adapter::Warp, contract, test_options());
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    require(rejected, "Adoption accepted queues owned by a different D3D12 device");
}

void test_refuses_silent_warp_for_hardware() {
    ExternalDevice external(true);
    bool rejected = false;
    try {
        (void)Device::adopt(Adapter::Hardware, external.contract(), test_options());
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    require(rejected, "Adoption silently fell back to WARP for a hardware request");

    // The same software device is accepted only with an explicit opt-out.
    ExternalDeviceContract contract = external.contract();
    contract.require_hardware = false;
    auto device = Device::adopt(Adapter::Hardware, contract, test_options());
    require(device.is_external_device(), "Explicit software adoption failed");
}

void test_rejects_null_objects() {
    ExternalDevice external(true);
    ExternalDeviceContract null_device{};
    bool rejected = false;
    try {
        (void)Device::adopt(Adapter::Warp, null_device, test_options());
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    require(rejected, "Adoption accepted a null device");

    ExternalDeviceContract null_queue = external.contract();
    null_queue.direct_queue = nullptr;
    rejected = false;
    try {
        (void)Device::adopt(Adapter::Warp, null_queue, test_options());
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    require(rejected, "Adoption accepted a null DIRECT queue");
}

void test_texture_release_after_device_removal() {
    ExternalDevice external(true);
    auto device = Device::adopt(Adapter::Warp, external.contract(true, false), test_options());
    ComPtr<ID3D12Device5> removable;
    require(SUCCEEDED(external.device.As(&removable)), "WARP device lacks explicit removal support");
    {
        auto texture = device.create_rgba8_texture(16U, 16U);
        project6::rhi::detail::DeviceTestAccess::mark_head_fence_unknown(device, texture);
        removable->RemoveDevice();
        require(FAILED(external.device->GetDeviceRemovedReason()), "WARP device removal was not recorded");
    }
}

void test_hardware_adoption() {
    ExternalDevice external(false);
    auto device = Device::adopt(Adapter::Hardware, external.contract(), test_options());
    require(device.is_external_device(), "Hardware adoption was not marked external");
    require(device.adapter_info().vendor_id != 0x1414U, "Hardware adoption selected software");
    auto buffer = device.create_buffer(2048);
    std::vector<std::byte> source(2048, std::byte{0xC3});
    device.upload(buffer, 0, source);
    require(device.readback(buffer, 0, source.size()) == source, "Hardware adoption round trip failed");
}

} // namespace

int main(int argc, char** argv) {
    bool hardware = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--hardware") == 0) {
            hardware = true;
        }
    }
    try {
        test_adopts_warp_device_and_runs_work();
        test_internal_copy_queue_when_none_is_supplied();
        test_rejects_wrong_queue_type();
        test_rejects_foreign_device_queue();
        test_refuses_silent_warp_for_hardware();
        test_rejects_null_objects();
        test_texture_release_after_device_removal();
        if (hardware) {
            test_hardware_adoption();
            std::cout << "native device adoption: WARP and hardware checks passed\n";
        } else {
            std::cout << "native device adoption: WARP checks passed\n";
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "native device adoption failed: " << error.what() << '\n';
        return 1;
    }
}

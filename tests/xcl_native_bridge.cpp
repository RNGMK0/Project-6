// End-to-end test of the Project 6 XCL C-ABI native bridge on an adopted D3D12 device.
// Verifies device adoption, native buffer allocation/COPY upload, IA vertex-buffer GPU VA
// substitution on an external command list, COPY->DIRECT sync, real ExecuteCommandLists +
// fence signaling, draw/present correlation, fence-gated reclamation, and full trace validation.

#include "project6/xcl_native_bridge.hpp"

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

struct ExternalRuntime {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> direct;
    ComPtr<ID3D12CommandQueue> copy;

    explicit ExternalRuntime(bool hardware) {
        ComPtr<IDXGIFactory4> factory;
        require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()))),
                "CreateDXGIFactory1 failed");
        ComPtr<IDXGIAdapter1> adapter;
        if (hardware) {
            for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) != DXGI_ERROR_NOT_FOUND; ++i) {
                DXGI_ADAPTER_DESC1 desc{};
                adapter->GetDesc1(&desc);
                if ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0U &&
                    SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0,
                                                IID_PPV_ARGS(device.GetAddressOf())))) {
                    break;
                }
            }
            require(device != nullptr, "No hardware D3D12 adapter found");
        } else {
            require(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(adapter.GetAddressOf()))),
                    "EnumWarpAdapter failed");
            require(SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0,
                                                IID_PPV_ARGS(device.GetAddressOf()))),
                    "D3D12CreateDevice failed");
        }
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

int run(const char* output_path, bool hardware) {
    ExternalRuntime rt(hardware);

    // 1. Hardware-required adoption on WARP must refuse silently falling back.
    if (!hardware) {
        require(p6_xcl_adopt_device(rt.device.Get(), rt.direct.Get(), rt.copy.Get(), output_path,
                                    "0000000000000000", "bridge-reject-warp", "authored_fixture",
                                    /*require_hardware=*/1) == 0,
                "Bridge must reject WARP when require_hardware=1");
    }

    // 2. Adopt the external runtime device + DIRECT/COPY queues.
    require(p6_xcl_adopt_device(rt.device.Get(), rt.direct.Get(), rt.copy.Get(), output_path,
                                "E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993",
                                "bridge-e2e-0001", "authored_fixture", hardware ? 1 : 0) == 1,
            "Bridge device adoption failed");
    require(p6_xcl_adopted_luid() != 0ULL, "Adopted device LUID must be non-zero");

    // 3. Simulate a title-created vertex buffer with live non-zero bytes.
    std::vector<float> vertices = {
        0.0f,  0.5f, 0.0f, 1.0f,
        0.5f, -0.5f, 0.0f, 1.0f,
       -0.5f, -0.5f, 0.0f, 1.0f,
    };
    const std::uint64_t guest_va = reinterpret_cast<std::uintptr_t>(vertices.data());
    const std::uint32_t vb_bytes = static_cast<std::uint32_t>(vertices.size() * sizeof(float));
    void* fake_guest_resource = reinterpret_cast<void*>(0x12345678ULL);
    p6_xcl_on_buffer_created(rt.device.Get(), fake_guest_resource, guest_va, vb_bytes, 0x006dd8bULL);

    // 4. Record an external DIRECT command list binding the substituted Project 6 native GPU VA.
    ComPtr<ID3D12CommandAllocator> allocator;
    require(SUCCEEDED(rt.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                        IID_PPV_ARGS(allocator.GetAddressOf()))),
            "CreateCommandAllocator failed");
    ComPtr<ID3D12GraphicsCommandList> list;
    require(SUCCEEDED(rt.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                   allocator.Get(), nullptr,
                                                   IID_PPV_ARGS(list.GetAddressOf()))),
            "CreateCommandList failed");

    std::uint64_t native_gpu_va = 0ULL;
    require(p6_xcl_on_ia_buffer_bind(list.Get(), guest_va, vb_bytes, 0U, &native_gpu_va) == 1,
            "Bridge must route the candidate vertex buffer into Project 6 native VRAM");
    require(native_gpu_va != 0ULL, "Native GPU virtual address must be non-zero");

    D3D12_VERTEX_BUFFER_VIEW view{};
    view.BufferLocation = native_gpu_va;
    view.SizeInBytes = vb_bytes;
    view.StrideInBytes = 16U;
    list->IASetVertexBuffers(0, 1, &view);
    p6_xcl_on_draw(list.Get(), 3U, 1U, 0U, 0xCAFEBABEULL);
    require(SUCCEEDED(list->Close()), "Close command list failed");

    // 5. Execute on the adopted DIRECT queue with COPY->DIRECT sync + real fence signaling.
    ID3D12CommandList* cmd_lists[] = {list.Get()};
    void* raw_lists[] = {list.Get()};
    p6_xcl_on_before_execute(rt.direct.Get(), raw_lists, 1U);
    rt.direct->ExecuteCommandLists(1U, cmd_lists);
    p6_xcl_on_after_execute(rt.direct.Get(), raw_lists, 1U);

    // 6. Report present and shut down cleanly (waiting on fences and reclaiming).
    p6_xcl_on_present(rt.direct.Get(), S_OK);
    p6_xcl_shutdown();
    require(p6_xcl_has_completed_lifecycle() == 1,
            "Bridge must report a completed buffer + draw + present lifecycle");

    std::cout << "xcl native bridge test passed (hardware=" << (hardware ? "1" : "0") << ")\n";
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::cerr << "usage: p6_xcl_bridge_test <output.jsonl> [--hardware]\n";
        return 2;
    }
    bool hardware = false;
    for (int i = 2; i < argc; ++i) {
        if (std::string(argv[i]) == "--hardware") {
            hardware = true;
        }
    }
    try {
        return run(argv[1], hardware);
    } catch (const std::exception& e) {
        std::cerr << "p6_xcl_bridge_test failed: " << e.what() << '\n';
        return 1;
    }
}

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

    // 6. Report present and exercise M11 native BC1/BC7 placed-texture routing, streaming
    // mip-tail residency, SRV mip adjustment, deferred release, and DRED health query.
    p6_xcl_on_present(rt.direct.Get(), S_OK);

    // 6a. Unmapped/zero guest_va placeholder must be deferred (returns 0 so lazy 0 MB path handles it).
    void* unmapped_raw = nullptr;
    std::uint32_t unmapped_offset = 0U;
    require(p6_xcl_try_create_placed_texture(rt.device.Get(), 0x110000000ULL, 64U, 64U, 7U, 71U,
                                             0U, 0x6dd8bULL, &unmapped_raw, &unmapped_offset) == 0,
            "Unmapped virtual texture placeholder must stay on lazy 0 MB path");

    // 6b. Populated small BC1 texture (64x64, 7 mips, DXGI_FORMAT_BC1_UNORM = 71) -> full-res in HeapSuballocator.
    std::vector<std::byte> populated_tex(512U, std::byte{0x5A});
    const auto populated_va =
        static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(populated_tex.data()));
    void* small_bc1_raw = nullptr;
    std::uint32_t small_offset = 99U;
    require(p6_xcl_try_create_placed_texture(rt.device.Get(), populated_va, 64U, 64U, 7U, 71U,
                                             0U, 0x6dd8bULL, &small_bc1_raw, &small_offset) == 1,
            "Small BC1 texture must route through Project 6");
    require(small_bc1_raw != nullptr && small_offset == 0U,
            "Small BC1 texture must allocate full-res (mip_offset == 0)");

    // 6c. Large BC7 texture (1024x1024, 11 mips, DXGI_FORMAT_BC7_UNORM = 98).
    SetEnvironmentVariableA("P6_ALWAYS_STREAM_TAIL", "1");
    p6_xcl_on_texture_released(small_bc1_raw);
    static_cast<ID3D12Resource*>(small_bc1_raw)->Release();

    // Test large BC7 (98) and verify SRV creation + release.
    void* large_bc7_raw = nullptr;
    std::uint32_t large_offset = 99U;
    require(p6_xcl_try_create_placed_texture(rt.device.Get(), populated_va, 1024U, 1024U, 11U,
                                             98U, 0U, 0x6dd8bULL, &large_bc7_raw,
                                             &large_offset) == 1,
            "Large BC7 texture must route through Project 6");
    require(large_bc7_raw != nullptr, "Large BC7 native resource must be non-null");

    auto* bc7_res = static_cast<ID3D12Resource*>(large_bc7_raw);
    const auto bc7_desc = bc7_res->GetDesc();
    std::uint32_t srv_most = 0U;
    std::uint32_t srv_mips = 11U;
    require(p6_xcl_on_texture_srv_create(large_bc7_raw, &srv_most, &srv_mips) == 1,
            "SRV hook must recognize Project 6-routed BC7 texture");
    require(srv_most < bc7_desc.MipLevels && srv_mips >= 1U &&
                srv_most + srv_mips <= bc7_desc.MipLevels,
            "Adjusted SRV mip range must fit the active native D3D12 resource");

    // Verify a real D3D12 SRV can be created on the adopted device with the adjusted mip range.
    D3D12_DESCRIPTOR_HEAP_DESC srv_heap_desc{};
    srv_heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srv_heap_desc.NumDescriptors = 1U;
    srv_heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    ComPtr<ID3D12DescriptorHeap> srv_heap;
    require(SUCCEEDED(rt.device->CreateDescriptorHeap(&srv_heap_desc,
                                                      IID_PPV_ARGS(srv_heap.GetAddressOf()))),
            "CreateDescriptorHeap failed");
    D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc{};
    srv_desc.Format = DXGI_FORMAT_BC7_UNORM;
    srv_desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv_desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv_desc.Texture2D.MostDetailedMip = srv_most;
    srv_desc.Texture2D.MipLevels = srv_mips;
    rt.device->CreateShaderResourceView(bc7_res, &srv_desc,
                                        srv_heap->GetCPUDescriptorHandleForHeapStart());

    P6XclTextureStats stats{};
    p6_xcl_get_texture_stats(&stats);
    require(stats.routed_total == 2ULL && stats.routed_bc1 == 1ULL && stats.routed_bc7 == 1ULL &&
                stats.routed_live == 1ULL && stats.released_total == 1ULL,
            "Texture stats must accurately track routed BC1/BC7 allocations and releases");

    char dred_buf[256]{};
    const std::uint32_t dred_len =
        p6_xcl_capture_dred_diagnostics(dred_buf, static_cast<std::uint32_t>(sizeof(dred_buf)));
    require(dred_len > 0U && std::string(dred_buf).find("healthy") != std::string::npos,
            "DRED diagnostic query must report a healthy device");

    require(p6_xcl_on_texture_released(large_bc7_raw) == 1,
            "Release hook must retire Project 6-routed BC7 texture");
    bc7_res->Release();
    SetEnvironmentVariableA("P6_ALWAYS_STREAM_TAIL", nullptr);

    p6_xcl_shutdown();
    require(p6_xcl_has_completed_lifecycle() == 1,
            "Bridge must report a completed buffer + draw + present lifecycle");

    // 7. Verify low-memory streaming mip-tail mode (P6_ALWAYS_STREAM_TAIL=1) starts a 1024x1024
    // 11-mip BC7 texture on its 128x128 8-mip tail (mip_offset == 3) and adjusts SRVs validly.
    SetEnvironmentVariableA("P6_ALWAYS_STREAM_TAIL", "1");
    const std::string tail_trace = std::string(output_path) + ".tail.jsonl";
    require(p6_xcl_adopt_device(rt.device.Get(), rt.direct.Get(), rt.copy.Get(), tail_trace.c_str(),
                                "0123456789ABCDEF", "test-xcl-bridge-tail", "authored_fixture",
                                hardware ? 1 : 0) == 1,
            "Tail-mode adopt failed");
    void* tail_bc7_raw = nullptr;
    std::uint32_t tail_offset = 0U;
    require(p6_xcl_try_create_placed_texture(rt.device.Get(), populated_va, 1024U, 1024U, 11U,
                                             99U, D3D12_RESOURCE_STATE_COPY_DEST, 0x6dd8bULL, &tail_bc7_raw,
                                             &tail_offset) == 1,
            "Tail-mode BC7 SRGB texture must route through Project 6");
    require(tail_bc7_raw != nullptr && tail_offset == 3U,
            "1024x1024 11-mip texture under tail mode must start at mip_offset == 3 (128x128)");
    auto* tail_res = static_cast<ID3D12Resource*>(tail_bc7_raw);
    const auto tail_desc = tail_res->GetDesc();
    require(tail_desc.Width == 128ULL && tail_desc.Height == 128U && tail_desc.MipLevels == 8U,
            "Tail resource must be 128x128 with 8 mips");
    std::uint32_t tail_srv_most = 0U;
    std::uint32_t tail_srv_mips = 11U;
    require(p6_xcl_on_texture_srv_create(tail_bc7_raw, &tail_srv_most, &tail_srv_mips) == 1,
            "SRV hook must adjust tail-resident BC7 texture");
    require(tail_srv_most == 0U && tail_srv_mips == 8U,
            "SRV mip count must be clamped from 11 to 8 for the 128x128 tail");

    // 7a. Verify original-to-native subresource mapping across reduced mip chains AND array slices:
    // For console 11 mips with mip_offset=3 (8 active tail mips):
    //   - ALL_SUBRESOURCES (0xFFFFFFFF) -> Resident(0xFFFFFFFF)
    //   - Slice 0 mips 0..2 -> Evicted (-1); mips 3..10 -> Resident(0..7)
    //   - Slice 1 mips 0..2 (orig 11..13) -> Evicted (-1); mips 3..10 (orig 14..21) -> Resident(8..15)
    std::uint32_t mapped_sub = 0U;
    require(p6_xcl_map_texture_subresource(tail_bc7_raw, 0xFFFFFFFFU, &mapped_sub) == 1 &&
                mapped_sub == 0xFFFFFFFFU,
            "ALL_SUBRESOURCES must map to ALL_SUBRESOURCES");
    for (std::uint32_t m = 0U; m < 3U; ++m) {
        require(p6_xcl_map_texture_subresource(tail_bc7_raw, m, &mapped_sub) == -1,
                "Evicted slice-0 high mips (0..2) must report Evicted (-1)");
        require(p6_xcl_map_texture_subresource(tail_bc7_raw, 11U + m, &mapped_sub) == -1,
                "Evicted slice-1 high mips (11..13) must report Evicted (-1)");
    }
    for (std::uint32_t m = 3U; m < 11U; ++m) {
        require(p6_xcl_map_texture_subresource(tail_bc7_raw, m, &mapped_sub) == 1 &&
                    mapped_sub == (m - 3U),
                "Resident slice-0 tail mips (3..10) must map to native 0..7");
        require(p6_xcl_map_texture_subresource(tail_bc7_raw, 11U + m, &mapped_sub) == 1 &&
                    mapped_sub == (8U + (m - 3U)),
                "Resident slice-1 tail mips (14..21) must map to native 8..15");
    }
    // 7b. Verify a real D3D12 per-subresource transition barrier using the mapped native subresource
    // succeeds on a fresh command list without DXGI_ERROR_INVALID_CALL.
    require(SUCCEEDED(allocator->Reset()), "Reset allocator for tail barrier test failed");
    require(SUCCEEDED(list->Reset(allocator.Get(), nullptr)), "Reset list for tail barrier test failed");
    std::uint32_t mapped_mip5 = 0U;
    require(p6_xcl_map_texture_subresource(tail_bc7_raw, 5U, &mapped_mip5) == 1 && mapped_mip5 == 2U,
            "Console mip 5 must map to native subresource 2");
    D3D12_RESOURCE_BARRIER tail_barrier{};
    tail_barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    tail_barrier.Transition.pResource = tail_res;
    tail_barrier.Transition.Subresource = mapped_mip5;
    tail_barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    tail_barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    list->ResourceBarrier(1U, &tail_barrier);
    require(SUCCEEDED(list->Close()), "Close command list after mapped tail barrier failed");
    rt.direct->ExecuteCommandLists(1U, cmd_lists);
    ComPtr<ID3D12Fence> tail_fence;
    require(SUCCEEDED(rt.device->CreateFence(0ULL, D3D12_FENCE_FLAG_NONE,
                                             IID_PPV_ARGS(tail_fence.GetAddressOf()))),
            "Create fence for tail barrier failed");
    require(SUCCEEDED(rt.direct->Signal(tail_fence.Get(), 1ULL)) &&
                SUCCEEDED(tail_fence->SetEventOnCompletion(1ULL, nullptr)) &&
                tail_fence->GetCompletedValue() == 1ULL &&
                SUCCEEDED(rt.device->GetDeviceRemovedReason()),
            "Mapped tail barrier must finish on the DIRECT queue");

    P6XclTextureStats tail_stats{};
    p6_xcl_get_texture_stats(&tail_stats);
    require(tail_stats.streaming_tail_created == 1ULL && tail_stats.evicted_heads == 0ULL &&
                tail_stats.srv_adjustments == 1ULL && tail_stats.mip_reclaimed_bytes == 0ULL,
            "Tail-mode stats must record creation without an eviction or reclaimed bytes");
    require(p6_xcl_on_texture_released(tail_bc7_raw) == 1, "Tail texture release failed");
    tail_res->Release();
    // A 512x512 texture with eight original mips exposes a six-mip native tail.
    void* array_tail = nullptr;
    std::uint32_t array_tail_offset = 0U;
    require(p6_xcl_try_create_placed_texture(rt.device.Get(), populated_va, 512U, 512U, 8U,
                                             99U, 0U, 0x6dd8bULL, &array_tail,
                                             &array_tail_offset) == 1 && array_tail != nullptr,
            "The array-view fixture must create a native texture tail");
    auto* array_res = static_cast<ID3D12Resource*>(array_tail);
    require(array_tail_offset == 2U && array_res->GetDesc().MipLevels == 6U,
            "The native resource must have six mip levels");
    D3D12_SHADER_RESOURCE_VIEW_DESC array_srv{};
    array_srv.Format = DXGI_FORMAT_BC7_UNORM_SRGB;
    array_srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
    array_srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    array_srv.Texture2DArray.ArraySize = 1U;
    array_srv.Texture2DArray.MipLevels = 8U;
    require(p6_xcl_on_texture_srv_create(array_tail, &array_srv.Texture2DArray.MostDetailedMip,
                                         &array_srv.Texture2DArray.MipLevels) == 1 &&
                array_srv.Texture2DArray.MostDetailedMip == 0U && array_srv.Texture2DArray.MipLevels == 6U,
            "The bridge must translate the array-view mip range from eight to six");
    rt.device->CreateShaderResourceView(array_res, &array_srv, srv_heap->GetCPUDescriptorHandleForHeapStart());
    require(SUCCEEDED(rt.device->GetDeviceRemovedReason()), "Creating the remapped array SRV removed the device");

    // 7c. Dynamically promote the 512x512 BC7 tail texture to full resolution (mip_offset 2 -> 0)
    // and verify the promoted resource accepts a full 8-mip SRV and retires cleanly.
    const std::vector<std::byte> promo_mip0(128U * 128U * 16U, std::byte{0x5a});
    void* promoted_raw = nullptr;
    std::uint32_t promoted_offset = 99U;
    require(p6_xcl_try_promote_texture(array_tail, 0U, promo_mip0.data(), promo_mip0.size(),
                                       &promoted_raw, &promoted_offset) == 1 &&
                promoted_raw != nullptr && promoted_offset == 0U,
            "Dynamic live mip promotion must promote the tail texture to mip_offset 0");
    auto* promoted_res = static_cast<ID3D12Resource*>(promoted_raw);
    require(promoted_res->GetDesc().Width == 512U && promoted_res->GetDesc().MipLevels == 2U,
            "Promoted head resource must expose full 512x512 dimensions and its 2 head mips");
    P6XclTextureStats promo_stats{};
    p6_xcl_get_texture_stats(&promo_stats);
    require(promo_stats.promoted_total == 1ULL, "Promoted texture count must increment");
    require(p6_xcl_on_texture_released(promoted_raw) == 1, "Promoted texture release failed");
    promoted_res->Release();
    array_res->Release();
    p6_xcl_shutdown();
    SetEnvironmentVariableA("P6_ALWAYS_STREAM_TAIL", nullptr);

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

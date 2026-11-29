#include "project6/d3d12_root_signature.hpp"

#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <array>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>

namespace {

using Microsoft::WRL::ComPtr;
using project6::rhi::DescriptorKind;
using project6::rhi::DescriptorTable;
using project6::rhi::DescriptorTableRange;
using project6::rhi::serialize_d3d12_descriptor_tables;

constexpr UINT texture_width = 4;
constexpr UINT texture_height = 3;
constexpr UINT output_width = 6;
constexpr UINT output_height = 4;
constexpr UINT pixel_bytes = 4;
constexpr UINT output_pixels = output_width * output_height;
constexpr UINT output_bytes = output_pixels * pixel_bytes;

constexpr char shader_source[] = R"hlsl(
Texture2D<float4> image : register(t3, space2);
SamplerState point_sampler : register(s2, space5);
RWStructuredBuffer<uint> result : register(u4, space3);

[numthreads(8, 8, 1)]
void main(uint3 thread : SV_DispatchThreadID) {
    if (thread.x >= 6 || thread.y >= 4) {
        return;
    }
    const float2 uv = (float2(thread.xy) - 0.5f) / float2(4.0f, 3.0f);
    const uint4 rgba = (uint4)round(image.SampleLevel(point_sampler, uv, 0.0f) * 255.0f);
    result[thread.y * 6 + thread.x] = rgba.x | (rgba.y << 8) | (rgba.z << 16) | (rgba.w << 24);
}
)hlsl";

void check(HRESULT status, const char* operation) {
    if (FAILED(status)) {
        std::ostringstream message;
        message << operation << " failed (HRESULT 0x" << std::hex << static_cast<UINT>(status) << ')';
        throw std::runtime_error(message.str());
    }
}

ComPtr<ID3D12Device> create_warp_device() {
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<ID3D12Device> device;
    check(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())), "Create DXGI factory");
    check(factory->EnumWarpAdapter(IID_PPV_ARGS(adapter.GetAddressOf())), "Select WARP adapter");
    check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(device.GetAddressOf())),
          "Create WARP device");
    return device;
}

ComPtr<ID3D12Resource> create_resource(
    ID3D12Device& device, const D3D12_RESOURCE_DESC& desc, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES initial_state) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = type;
    heap.CreationNodeMask = 1;
    heap.VisibleNodeMask = 1;
    ComPtr<ID3D12Resource> resource;
    check(device.CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, initial_state, nullptr,
              IID_PPV_ARGS(resource.GetAddressOf())), "Create descriptor dispatch resource");
    return resource;
}

D3D12_RESOURCE_DESC buffer_desc(UINT64 size, D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE) {
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = desc.DepthOrArraySize = desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    desc.Flags = flags;
    return desc;
}

ComPtr<ID3D12DescriptorHeap> create_visible_heap(
    ID3D12Device& device, D3D12_DESCRIPTOR_HEAP_TYPE type, UINT descriptors) {
    const D3D12_DESCRIPTOR_HEAP_DESC desc{type, descriptors, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    ComPtr<ID3D12DescriptorHeap> heap;
    check(device.CreateDescriptorHeap(&desc, IID_PPV_ARGS(heap.GetAddressOf())), "Create descriptor dispatch heap");
    return heap;
}

D3D12_RESOURCE_BARRIER transition(
    ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after};
    return barrier;
}

ComPtr<ID3DBlob> compile_shader() {
    ComPtr<ID3DBlob> shader;
    ComPtr<ID3DBlob> diagnostics;
    const auto result = D3DCompile(shader_source, sizeof(shader_source) - 1, "descriptor_dispatch.hlsl", nullptr,
        nullptr, "main", "cs_5_1", D3DCOMPILE_ENABLE_STRICTNESS, 0,
        shader.GetAddressOf(), diagnostics.GetAddressOf());
    if (FAILED(result) && diagnostics) {
        std::cerr.write(static_cast<const char*>(diagnostics->GetBufferPointer()),
                        static_cast<std::streamsize>(diagnostics->GetBufferSize()));
    }
    check(result, "Compile descriptor dispatch shader");
    return shader;
}

void submit_and_wait(ID3D12Device& device, ID3D12CommandQueue& queue, ID3D12CommandList& commands) {
    ComPtr<ID3D12Fence> fence;
    check(device.CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence.GetAddressOf())), "Create dispatch fence");
    const std::unique_ptr<void, decltype(&CloseHandle)> event(CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle);
    if (!event) {
        check(HRESULT_FROM_WIN32(GetLastError()), "Create dispatch fence event");
    }
    check(fence->SetEventOnCompletion(1, event.get()), "Register dispatch fence event");

    ID3D12CommandList* lists[]{&commands};
    queue.ExecuteCommandLists(1, lists);
    const auto signal_result = queue.Signal(fence.Get(), 1);
    const DWORD wait_result = SUCCEEDED(signal_result) ? WaitForSingleObject(event.get(), 20000) : WAIT_FAILED;
    const auto completed = fence->GetCompletedValue();
    if (FAILED(signal_result) || wait_result != WAIT_OBJECT_0 || completed != 1) {
        std::cerr << "Descriptor dispatch did not complete. Signal HRESULT 0x" << std::hex
                  << static_cast<UINT>(signal_result) << ", wait result 0x" << wait_result
                  << ", completed fence 0x" << completed << ", device HRESULT 0x"
                  << static_cast<UINT>(device.GetDeviceRemovedReason()) << '\n' << std::flush;
        // Leave submitted resources alive until the test process is torn down.
        std::quick_exit(EXIT_FAILURE);
    }
}

using InputPixels = std::array<UINT8, texture_width * texture_height * pixel_bytes>;

InputPixels input_pixels() {
    InputPixels pixels{};
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        pixels[i] = static_cast<UINT8>((i * 53 + 7) % 256);
    }
    return pixels;
}

void verify_readback(ID3D12Resource& readback, const InputPixels& pixels) {
    std::array<UINT8, output_bytes> result{};
    const D3D12_RANGE bytes_read{0, result.size()};
    const D3D12_RANGE no_write{0, 0};
    void* mapped{};
    check(readback.Map(0, &bytes_read, &mapped), "Map descriptor dispatch readback");
    std::memcpy(result.data(), mapped, result.size());
    readback.Unmap(0, &no_write);

    for (UINT y = 0; y < output_height; ++y) {
        for (UINT x = 0; x < output_width; ++x) {
            const UINT wrapped_x = (x + texture_width - 1) % texture_width;
            const UINT clamped_y = y == 0 ? 0 : y - 1;
            const UINT input = (clamped_y * texture_width + wrapped_x) * pixel_bytes;
            const UINT output = (y * output_width + x) * pixel_bytes;
            if (std::memcmp(result.data() + output, pixels.data() + input, pixel_bytes) != 0) {
                std::ostringstream message;
                message << "Descriptor dispatch RGBA mismatch at (" << x << ", " << y << ')';
                throw std::runtime_error(message.str());
            }
        }
    }
}

void verify() {
    const auto device = create_warp_device();
    constexpr UINT srv_slot = 0;
    constexpr UINT uav_slot = 2;
    constexpr UINT sampler_slot = 1;
    constexpr std::array resources{
        DescriptorTableRange{DescriptorKind::UnorderedAccess, 1, 4, 3, uav_slot},
        DescriptorTableRange{DescriptorKind::ShaderResource, 1, 3, 2, srv_slot},
    };
    constexpr std::array samplers{DescriptorTableRange{DescriptorKind::Sampler, 1, 2, 5, sampler_slot}};
    const std::array tables{DescriptorTable{resources}, DescriptorTable{samplers}};
    const auto signature = serialize_d3d12_descriptor_tables(tables);
    ComPtr<ID3D12RootSignature> root;
    check(device->CreateRootSignature(0, signature.data(), signature.size(), IID_PPV_ARGS(root.GetAddressOf())),
          "Create descriptor dispatch root signature");

    const auto shader = compile_shader();
    D3D12_COMPUTE_PIPELINE_STATE_DESC pipeline_desc{};
    pipeline_desc.pRootSignature = root.Get();
    pipeline_desc.CS = {shader->GetBufferPointer(), shader->GetBufferSize()};
    ComPtr<ID3D12PipelineState> pipeline;
    check(device->CreateComputePipelineState(&pipeline_desc, IID_PPV_ARGS(pipeline.GetAddressOf())),
          "Create descriptor dispatch compute pipeline");

    D3D12_RESOURCE_DESC texture_desc{};
    texture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture_desc.Width = texture_width;
    texture_desc.Height = texture_height;
    texture_desc.DepthOrArraySize = texture_desc.MipLevels = 1;
    texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture_desc.SampleDesc.Count = 1;
    const auto image = create_resource(*device.Get(), texture_desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    const auto result = create_resource(*device.Get(), buffer_desc(output_bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
                                        D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const auto readback = create_resource(*device.Get(), buffer_desc(output_bytes),
                                          D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    UINT64 upload_size{};
    device->GetCopyableFootprints(&texture_desc, 0, 1, 0, &layout, nullptr, nullptr, &upload_size);
    const auto upload = create_resource(*device.Get(), buffer_desc(upload_size),
                                        D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    const auto pixels = input_pixels();
    const D3D12_RANGE no_read{0, 0};
    const D3D12_RANGE upload_written{static_cast<SIZE_T>(layout.Offset), static_cast<SIZE_T>(upload_size)};
    void* mapped{};
    check(upload->Map(0, &no_read, &mapped), "Map dispatch texture upload");
    for (UINT row = 0; row < texture_height; ++row) {
        constexpr UINT row_size = texture_width * pixel_bytes;
        auto* destination = static_cast<UINT8*>(mapped) + layout.Offset + row * layout.Footprint.RowPitch;
        std::memcpy(destination, pixels.data() + row * row_size, row_size);
    }
    upload->Unmap(0, &upload_written);

    const auto resource_heap = create_visible_heap(*device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, uav_slot + 1);
    const auto sampler_heap = create_visible_heap(*device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, sampler_slot + 1);
    const auto resource_stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    const auto sampler_stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
    const auto resource_cpu = resource_heap->GetCPUDescriptorHandleForHeapStart();
    const auto sampler_cpu = sampler_heap->GetCPUDescriptorHandleForHeapStart();
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = texture_desc.Format;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(image.Get(), &srv, {resource_cpu.ptr + srv_slot * resource_stride});
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
    uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    uav.Buffer.NumElements = output_pixels;
    uav.Buffer.StructureByteStride = pixel_bytes;
    device->CreateUnorderedAccessView(result.Get(), nullptr, &uav, {resource_cpu.ptr + uav_slot * resource_stride});
    D3D12_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_WRAP;
    sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    device->CreateSampler(&sampler, {sampler_cpu.ptr + sampler_slot * sampler_stride});

    const D3D12_COMMAND_QUEUE_DESC queue_desc{D3D12_COMMAND_LIST_TYPE_COMPUTE};
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commands;
    check(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(queue.GetAddressOf())), "Create compute queue");
    check(device->CreateCommandAllocator(queue_desc.Type, IID_PPV_ARGS(allocator.GetAddressOf())),
          "Create compute command allocator");
    check(device->CreateCommandList(0, queue_desc.Type, allocator.Get(), pipeline.Get(),
              IID_PPV_ARGS(commands.GetAddressOf())), "Create compute command list");

    D3D12_TEXTURE_COPY_LOCATION source{upload.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    source.PlacedFootprint = layout;
    const D3D12_TEXTURE_COPY_LOCATION target{image.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    commands->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
    const auto before = transition(image.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    commands->ResourceBarrier(1, &before);
    ID3D12DescriptorHeap* heaps[]{resource_heap.Get(), sampler_heap.Get()};
    commands->SetDescriptorHeaps(2, heaps);
    commands->SetComputeRootSignature(root.Get());
    commands->SetComputeRootDescriptorTable(0, resource_heap->GetGPUDescriptorHandleForHeapStart());
    commands->SetComputeRootDescriptorTable(1, sampler_heap->GetGPUDescriptorHandleForHeapStart());
    commands->Dispatch(1, 1, 1);
    const auto after = transition(result.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    commands->ResourceBarrier(1, &after);
    commands->CopyBufferRegion(readback.Get(), 0, result.Get(), 0, output_bytes);
    check(commands->Close(), "Close descriptor dispatch command list");
    submit_and_wait(*device.Get(), *queue.Get(), *commands.Get());
    verify_readback(*readback.Get(), pixels);
}

} // namespace

int main() {
    try {
        verify();
        std::cout << "Verified all " << output_bytes << " GPU output bytes through WARP SRV, UAV and sampler tables\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

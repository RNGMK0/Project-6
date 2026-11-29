#include "project6/rhi.hpp"
#include "project6/constant_ring.hpp"
#include "project6/d3d12_root_signature.hpp"
#include "d3d12_descriptor_slots.hpp"

#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace project6::rhi {

namespace {

using Microsoft::WRL::ComPtr;

enum class CopyCompletion { Submitted, Completed };

struct FormatInfo {
    DXGI_FORMAT native;
    std::uint32_t bytes_per_block;
    std::uint32_t block_extent = 1;
};

struct TextureSubresource {
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT width{};
    UINT height{};
    UINT rows{};
    std::size_t row_bytes{};
    std::size_t staging_bytes{};
    D3D12_RESOURCE_STATES current_state = D3D12_RESOURCE_STATE_COMMON;
};

std::wstring canonical_gpu_name(UINT vendor_id, UINT device_id, const wchar_t* dxgi_desc) {
    // Registry DriverDesc strings on Windows can be stale or overridden (e.g. reporting RTX 4090 on 10DE:25A2).
    // Identify hardware by PCI vendor/device IDs first.
    if (vendor_id == 0x10DEU && device_id == 0x25A2U) {
        return L"NVIDIA GeForce RTX 3050 Laptop GPU";
    }
    if (vendor_id == 0x1414U && device_id == 0x008CU) {
        return L"Microsoft Basic Render Driver";
    }
    return dxgi_desc ? std::wstring(dxgi_desc) : L"Unknown D3D12 Adapter";
}

D3D12_RESOURCE_STATES to_d3d12_state(ResourceState state) {
    switch (state) {
    case ResourceState::Common: return D3D12_RESOURCE_STATE_COMMON;
    case ResourceState::CopyDest: return D3D12_RESOURCE_STATE_COPY_DEST;
    case ResourceState::CopySource: return D3D12_RESOURCE_STATE_COPY_SOURCE;
    case ResourceState::ShaderResource:
        return D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    case ResourceState::UnorderedAccess: return D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    case ResourceState::RenderTarget: return D3D12_RESOURCE_STATE_RENDER_TARGET;
    case ResourceState::DepthWrite: return D3D12_RESOURCE_STATE_DEPTH_WRITE;
    case ResourceState::DepthRead: return D3D12_RESOURCE_STATE_DEPTH_READ;
    }
    throw std::invalid_argument("Unsupported RHI ResourceState");
}

FormatInfo describe_texture_format(TextureFormat format) {
    switch (format) {
    case TextureFormat::Rgba8Unorm: return {DXGI_FORMAT_R8G8B8A8_UNORM, 4};
    case TextureFormat::Rgba8Srgb: return {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 4};
    case TextureFormat::Bgra8Unorm: return {DXGI_FORMAT_B8G8R8A8_UNORM, 4};
    case TextureFormat::Bgra8Srgb: return {DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, 4};
    case TextureFormat::R32Float: return {DXGI_FORMAT_R32_FLOAT, 4};
    case TextureFormat::R32Uint: return {DXGI_FORMAT_R32_UINT, 4};
    case TextureFormat::R9G9B9E5SharedExp: return {DXGI_FORMAT_R9G9B9E5_SHAREDEXP, 4};
    case TextureFormat::D32Float: return {DXGI_FORMAT_R32_TYPELESS, 4};
    case TextureFormat::Rgba16Float: return {DXGI_FORMAT_R16G16B16A16_FLOAT, 8};
    case TextureFormat::Rgba32Float: return {DXGI_FORMAT_R32G32B32A32_FLOAT, 16};
    case TextureFormat::Bc1Unorm: return {DXGI_FORMAT_BC1_UNORM, 8, 4};
    case TextureFormat::Bc3Unorm: return {DXGI_FORMAT_BC3_UNORM, 16, 4};
    case TextureFormat::Bc5Unorm: return {DXGI_FORMAT_BC5_UNORM, 16, 4};
    case TextureFormat::Bc7Unorm: return {DXGI_FORMAT_BC7_UNORM, 16, 4};
    }
    throw std::invalid_argument("Unsupported texture format");
}

bool is_blit_source_format(TextureFormat format) noexcept {
    switch (format) {
    case TextureFormat::Rgba8Unorm:
    case TextureFormat::Rgba8Srgb:
    case TextureFormat::Bgra8Unorm:
    case TextureFormat::Bgra8Srgb:
    case TextureFormat::R9G9B9E5SharedExp:
    case TextureFormat::D32Float:
    case TextureFormat::Rgba16Float:
    case TextureFormat::Bc1Unorm:
    case TextureFormat::Bc3Unorm:
    case TextureFormat::Bc5Unorm:
    case TextureFormat::Bc7Unorm:
        return true;
    case TextureFormat::R32Float:
    case TextureFormat::R32Uint:
    case TextureFormat::Rgba32Float:
        return false;
    }
    return false;
}

bool fits(TextureRegion2D region, std::uint32_t width, std::uint32_t height) {
    return region.width && region.height && region.x <= width && region.y <= height &&
        region.width <= width - region.x && region.height <= height - region.y;
}

UINT blocks_for(UINT pixels, UINT block_extent) {
    return (pixels + block_extent - 1) / block_extent;
}

void check(HRESULT status, const char* operation) {
    if (FAILED(status)) {
        std::ostringstream message;
        message << operation << " failed (HRESULT 0x" << std::hex
                << static_cast<std::uint32_t>(status) << ')';
        throw std::runtime_error(message.str());
    }
}

struct FenceEvent {
    HANDLE handle = CreateEventW(nullptr, FALSE, FALSE, nullptr);

    FenceEvent() {
        if (!handle) {
            check(HRESULT_FROM_WIN32(GetLastError()), "CreateEventW");
        }
    }
    FenceEvent(const FenceEvent&) = delete;
    FenceEvent& operator=(const FenceEvent&) = delete;
    ~FenceEvent() { CloseHandle(handle); }
};

ComPtr<IDXGIAdapter1> select_adapter(Adapter adapter) {
    ComPtr<IDXGIFactory4> factory;
    check(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())), "CreateDXGIFactory1");
    ComPtr<IDXGIAdapter1> candidate;
    if (adapter == Adapter::Warp) {
        check(factory->EnumWarpAdapter(IID_PPV_ARGS(candidate.GetAddressOf())), "EnumWarpAdapter");
        return candidate;
    }
    ComPtr<IDXGIFactory6> preference;
    factory.As(&preference);
    for (UINT index = 0; ; ++index) {
        const auto status = preference
            ? preference->EnumAdapterByGpuPreference(
                  index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(candidate.ReleaseAndGetAddressOf()))
            : factory->EnumAdapters1(index, candidate.ReleaseAndGetAddressOf());
        if (status == DXGI_ERROR_NOT_FOUND) {
            throw std::runtime_error("No D3D12-capable hardware adapter was found");
        }
        check(status, "Enumerate DXGI adapters");
        DXGI_ADAPTER_DESC1 desc{};
        check(candidate->GetDesc1(&desc), "GetDesc1");
        if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
            SUCCEEDED(D3D12CreateDevice(candidate.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr))) {
            return candidate;
        }
    }
}

D3D12_RESOURCE_BARRIER transition(
    ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after,
    UINT subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {resource, subresource, before, after};
    return barrier;
}

constexpr char blit_shaders[] = R"hlsl(
Texture2D<float4> image : register(t0);
cbuffer BlitConstants : register(b0) {
    float4 color_multiplier;
};

float4 vertex_main(uint index : SV_VertexID) : SV_Position {
    float2 corner = float2((index << 1) & 2, index & 2);
    return float4(corner.x * 2.0 - 1.0, 1.0 - corner.y * 2.0, 0.0, 1.0);
}

float4 pixel_main(float4 position : SV_Position) : SV_Target {
    return image.Load(int3(int2(position.xy), 0)) * color_multiplier;
}
)hlsl";

ComPtr<ID3DBlob> compile_shader(const char* entry, const char* target) {
    ComPtr<ID3DBlob> code;
    ComPtr<ID3DBlob> errors;
    const auto result = D3DCompile(blit_shaders, sizeof(blit_shaders) - 1, "project6_blit.hlsl",
        nullptr, nullptr, entry, target, D3DCOMPILE_ENABLE_STRICTNESS, 0,
        code.GetAddressOf(), errors.GetAddressOf());
    if (FAILED(result) && errors) {
        throw std::runtime_error(static_cast<const char*>(errors->GetBufferPointer()));
    }
    check(result, "D3DCompile");
    return code;
}

struct BlitTimestamps {
    static constexpr UINT queries_per_draw = 2;
    static constexpr auto bytes_per_draw = queries_per_draw * sizeof(UINT64);

    ComPtr<ID3D12QueryHeap> queries;
    ComPtr<ID3D12Resource> readback;
    const std::byte* mapped = nullptr;
    UINT64 frequency = 0;
    UINT64 ticks = 0;
    UINT64 count = 0;

    BlitTimestamps(ID3D12Device& device, ID3D12CommandQueue& queue, UINT slots, ComPtr<ID3D12Resource> storage)
        : readback(std::move(storage)) {
        check(queue.GetTimestampFrequency(&frequency), "Get direct queue timestamp frequency");
        if (frequency == 0) {
            throw std::runtime_error("D3D12 reported a zero timestamp frequency");
        }
        const D3D12_QUERY_HEAP_DESC desc{D3D12_QUERY_HEAP_TYPE_TIMESTAMP, slots * queries_per_draw, 0};
        check(device.CreateQueryHeap(&desc, IID_PPV_ARGS(queries.GetAddressOf())), "Create blit timestamp query heap");
        const D3D12_RANGE read{0, slots * bytes_per_draw};
        void* data = nullptr;
        check(readback->Map(0, &read, &data), "Map blit timestamp readback buffer");
        mapped = static_cast<const std::byte*>(data);
    }

    ~BlitTimestamps() {
        const D3D12_RANGE no_writes{0, 0};
        readback->Unmap(0, &no_writes);
    }

    void begin(ID3D12GraphicsCommandList& list, UINT slot) const {
        list.EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot * queries_per_draw);
    }

    void end(ID3D12GraphicsCommandList& list, UINT slot) const {
        const auto first = slot * queries_per_draw;
        list.EndQuery(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, first + 1);
        list.ResolveQueryData(queries.Get(), D3D12_QUERY_TYPE_TIMESTAMP, first, queries_per_draw,
                              readback.Get(), slot * bytes_per_draw);
    }

    UINT64 elapsed_ticks(UINT slot) const {
        std::array<UINT64, queries_per_draw> values;
        std::memcpy(values.data(), mapped + slot * bytes_per_draw, bytes_per_draw);
        if (values[1] < values[0]) {
            throw std::runtime_error("D3D12 blit timestamps are out of order");
        }
        return values[1] - values[0];
    }

    BlitGpuTiming take() noexcept {
        return {std::exchange(count, 0), 1000.0 * static_cast<double>(std::exchange(ticks, 0)) /
                                            static_cast<double>(frequency)};
    }
};

struct BlitPipeline {
    static constexpr UINT slot_count = 2;
    static constexpr UINT views_per_slot = 2;
    static constexpr auto upload_capacity = slot_count * ConstantRing::alignment;
    static_assert(ConstantRing::alignment == D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT);

    struct Slot {
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> commands;
    };

    ComPtr<ID3D12RootSignature> root;
    ComPtr<ID3D12PipelineState> pipeline;
    ComPtr<ID3D12DescriptorHeap> cpu_views;
    detail::D3D12DescriptorSlots descriptors;
    ComPtr<ID3D12DescriptorHeap> rtvs;
    ComPtr<ID3D12Resource> upload;
    ConstantRing constants{upload_capacity};
    std::byte* mapped_constants = nullptr;
    UINT view_stride;
    UINT rtv_stride;
    bool loaded_from_library = false;
    std::array<Slot, slot_count> slots;

    BlitPipeline(ID3D12Device& device, ComPtr<ID3D12Resource> constant_upload,
                 ID3D12PipelineLibrary* library, bool has_initial_library)
        : descriptors(device, slot_count, views_per_slot, 0), upload(std::move(constant_upload)),
          view_stride(device.GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV)),
          rtv_stride(device.GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV)) {
        create_pipeline(device, library, has_initial_library);
        cpu_views = create_heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, views_per_slot);
        rtvs = create_heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_RTV, slot_count);
        for (auto& slot : slots) {
            check(device.CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                      IID_PPV_ARGS(slot.allocator.GetAddressOf())), "Create blit command allocator");
            check(device.CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, slot.allocator.Get(), nullptr,
                      IID_PPV_ARGS(slot.commands.GetAddressOf())), "Create blit command list");
            check(slot.commands->Close(), "Close initial blit command list");
        }
        const D3D12_RANGE no_reads{0, 0};
        void* mapped = nullptr;
        check(upload->Map(0, &no_reads, &mapped), "Map blit constant upload buffer");
        mapped_constants = static_cast<std::byte*>(mapped);
    }

    ~BlitPipeline() {
        upload->Unmap(0, nullptr);
    }

    void record(ID3D12Device& device, UINT index, ID3D12Resource* source, ID3D12Resource* target,
                UINT width, UINT height, DXGI_FORMAT source_format, const BlitOptions& options,
                const ConstantAllocation& allocation, const BlitTimestamps* timestamps,
                D3D12_RESOURCE_STATES source_before = D3D12_RESOURCE_STATE_COMMON,
                D3D12_RESOURCE_STATES target_before = D3D12_RESOURCE_STATE_COMMON) const {
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = source_format;
        view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Texture2D.MostDetailedMip = options.source_mip;
        view.Texture2D.MipLevels = 1;
        const auto cpu_srv = cpu_views->GetCPUDescriptorHandleForHeapStart();
        device.CreateShaderResourceView(source, &view, cpu_srv);
        std::memcpy(mapped_constants + allocation.offset, options.color_multiplier.data(),
                    sizeof(options.color_multiplier));
        const D3D12_CONSTANT_BUFFER_VIEW_DESC cbv{
            upload->GetGPUVirtualAddress() + allocation.offset, static_cast<UINT>(allocation.size)
        };
        device.CreateConstantBufferView(&cbv, {cpu_srv.ptr + view_stride});
        device.CopyDescriptorsSimple(views_per_slot, descriptors.resource_cpu(index), cpu_srv,
                                     D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        auto rtv = rtvs->GetCPUDescriptorHandleForHeapStart();
        rtv.ptr += index * rtv_stride;
        device.CreateRenderTargetView(target, nullptr, rtv);

        const auto& slot = slots[index];
        auto* list = slot.commands.Get();
        check(slot.allocator->Reset(), "Reset blit command allocator");
        check(list->Reset(slot.allocator.Get(), pipeline.Get()), "Reset blit command list");
        if (timestamps) {
            timestamps->begin(*list, index);
        }
        const D3D12_RESOURCE_STATES source_draw_state =
            (source_before & D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE) != 0
                ? source_before
                : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        std::vector<D3D12_RESOURCE_BARRIER> before;
        if (source_before != source_draw_state) {
            before.push_back(transition(source, source_before, source_draw_state, options.source_mip));
        }
        if (target_before != D3D12_RESOURCE_STATE_RENDER_TARGET) {
            before.push_back(transition(target, target_before, D3D12_RESOURCE_STATE_RENDER_TARGET, 0));
        }
        if (!before.empty()) {
            list->ResourceBarrier(static_cast<UINT>(before.size()), before.data());
        }
        ID3D12DescriptorHeap* heaps[] = {descriptors.resource_heap()};
        list->SetDescriptorHeaps(1, heaps);
        list->SetGraphicsRootSignature(root.Get());
        list->SetGraphicsRootDescriptorTable(0, descriptors.resource_gpu(index));
        const D3D12_VIEWPORT viewport{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
        const D3D12_RECT bounds{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
        list->RSSetViewports(1, &viewport);
        list->RSSetScissorRects(1, &bounds);
        list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        list->DrawInstanced(3, 1, 0, 0);
        const std::array after{
            transition(source, source_draw_state, D3D12_RESOURCE_STATE_COMMON,
                       options.source_mip),
            transition(target, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COMMON, 0),
        };
        list->ResourceBarrier(static_cast<UINT>(after.size()), after.data());
        if (timestamps) {
            timestamps->end(*list, index);
        }
        check(list->Close(), "Close blit command list");
    }

private:
    static ComPtr<ID3D12DescriptorHeap> create_heap(
        ID3D12Device& device, D3D12_DESCRIPTOR_HEAP_TYPE type, UINT count) {
        const D3D12_DESCRIPTOR_HEAP_DESC desc{type, count, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
        ComPtr<ID3D12DescriptorHeap> heap;
        check(device.CreateDescriptorHeap(&desc, IID_PPV_ARGS(heap.GetAddressOf())), "Create blit descriptor heap");
        return heap;
    }

    void create_pipeline(ID3D12Device& device, ID3D12PipelineLibrary* library, bool has_initial_library) {
        constexpr std::array ranges{
            DescriptorTableRange{DescriptorKind::ShaderResource, 1, 0, 0},
            DescriptorTableRange{DescriptorKind::ConstantBuffer, 1, 0, 0},
        };
        static_assert(ranges.size() == views_per_slot);
        const std::array tables{DescriptorTable{ranges, ShaderVisibility::Pixel}};
        const auto serialized = serialize_d3d12_descriptor_tables(tables, true);
        check(device.CreateRootSignature(0, serialized.data(), serialized.size(),
                  IID_PPV_ARGS(root.GetAddressOf())), "Create blit root signature");
        const auto vertex = compile_shader("vertex_main", "vs_5_0");
        const auto pixel = compile_shader("pixel_main", "ps_5_0");
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = root.Get();
        desc.VS = {vertex->GetBufferPointer(), vertex->GetBufferSize()};
        desc.PS = {pixel->GetBufferPointer(), pixel->GetBufferSize()};
        desc.SampleMask = std::numeric_limits<UINT>::max();
        auto& blend = desc.BlendState.RenderTarget[0];
        blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
        blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_ZERO;
        blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
        blend.LogicOp = D3D12_LOGIC_OP_NOOP;
        blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
        desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.RasterizerState.DepthClipEnable = TRUE;
        desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        desc.DepthStencilState.FrontFace = {
            D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS
        };
        desc.DepthStencilState.BackFace = desc.DepthStencilState.FrontFace;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        static constexpr wchar_t kBlitPsoName[] = L"project6_blit_rgba8";
        if (library && has_initial_library &&
            SUCCEEDED(library->LoadGraphicsPipeline(kBlitPsoName, &desc, IID_PPV_ARGS(pipeline.GetAddressOf())))) {
            loaded_from_library = true;
            return;
        }
        check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(pipeline.GetAddressOf())),
              "Create blit pipeline state");
        if (library) {
            (void)library->StorePipeline(kBlitPsoName, pipeline.Get());
        }
    }
};

} // namespace

struct Device::State {
    AdapterInfo adapter_info;
    ComPtr<IDXGIAdapter1> dxgi_adapter;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commands;
    ComPtr<ID3D12Fence> fence;
    FenceEvent event;
    mutable std::mutex queue_mutex;
    UINT64 sequence = 0;
    HRESULT queue_error = S_OK;
    std::vector<std::byte> pipeline_cache_storage;
    ComPtr<ID3D12PipelineLibrary> pipeline_library;
    bool has_initial_pipeline_library = false;
    bool blit_loaded_from_cache = false;
    ComPtr<ID3D12DescriptorHeap> clear_dsv_heap;
    std::unique_ptr<BlitPipeline> blits;
    std::unique_ptr<BlitTimestamps> blit_timestamps;
    // Keep both resources alive until completion, including on a failed wait.
    ComPtr<ID3D12Resource> pending_resource;
    ComPtr<ID3D12Resource> pending_copy_peer;
    UINT64 copy_fence = 0;

    explicit State(Adapter kind, std::span<const std::byte> initial_pipeline_cache = {})
        : dxgi_adapter(select_adapter(kind)) {
        DXGI_ADAPTER_DESC1 desc{};
        check(dxgi_adapter->GetDesc1(&desc), "GetDesc1");
        const auto luid = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(desc.AdapterLuid.HighPart)) << 32) |
                          desc.AdapterLuid.LowPart;
        check(D3D12CreateDevice(dxgi_adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(device.GetAddressOf())),
              "D3D12CreateDevice");

        D3D12_FEATURE_DATA_ARCHITECTURE1 arch{};
        bool is_uma = false;
        bool is_cache_coherent_uma = false;
        if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE1, &arch, sizeof(arch)))) {
            is_uma = arch.UMA != FALSE;
            is_cache_coherent_uma = arch.CacheCoherentUMA != FALSE;
        }
        D3D12_FEATURE_DATA_D3D12_OPTIONS1 options1{};
        std::uint32_t wave_min = 0;
        std::uint32_t wave_max = 0;
        if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &options1, sizeof(options1))) &&
            options1.WaveOps != FALSE) {
            wave_min = options1.WaveLaneCountMin;
            wave_max = options1.WaveLaneCountMax;
        }
        adapter_info = {desc.Description, desc.VendorId, desc.DeviceId, desc.SubSysId, luid,
                        desc.DedicatedVideoMemory, is_uma, is_cache_coherent_uma, wave_min, wave_max,
                        canonical_gpu_name(desc.VendorId, desc.DeviceId, desc.Description)};

        D3D12_COMMAND_QUEUE_DESC queue_desc{};
        queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        check(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(queue.GetAddressOf())), "CreateCommandQueue");
        check(device->CreateCommandAllocator(queue_desc.Type, IID_PPV_ARGS(allocator.GetAddressOf())),
              "CreateCommandAllocator");
        check(device->CreateCommandList(
                  0, queue_desc.Type, allocator.Get(), nullptr, IID_PPV_ARGS(commands.GetAddressOf())),
              "CreateCommandList");
        check(commands->Close(), "Close initial command list");
        check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence.GetAddressOf())), "CreateFence");

        ComPtr<ID3D12Device1> device1;
        if (SUCCEEDED(device.As(&device1))) {
            if (initial_pipeline_cache.size() >= 64) {
                pipeline_cache_storage.assign(initial_pipeline_cache.begin(), initial_pipeline_cache.end());
                if (SUCCEEDED(device1->CreatePipelineLibrary(
                        pipeline_cache_storage.data(), pipeline_cache_storage.size(),
                        IID_PPV_ARGS(pipeline_library.GetAddressOf())))) {
                    has_initial_pipeline_library = true;
                } else {
                    pipeline_cache_storage.clear();
                }
            }
            if (!pipeline_library) {
                (void)device1->CreatePipelineLibrary(nullptr, 0, IID_PPV_ARGS(pipeline_library.GetAddressOf()));
            }
        }
    }

    ~State() {
        if (sequence == 0 || FAILED(device->GetDeviceRemovedReason())) {
            return;
        }
        if (FAILED(queue_error) && FAILED(queue->Signal(fence.Get(), sequence))) {
            return;
        }
        if (fence->GetCompletedValue() < sequence) {
            fence->SetEventOnCompletion(sequence, nullptr);
        }
    }

    ComPtr<ID3D12Resource> allocate(
        const D3D12_RESOURCE_DESC& desc, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state,
        const D3D12_CLEAR_VALUE* clear_value = nullptr) const {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = type;
        heap.CreationNodeMask = 1;
        heap.VisibleNodeMask = 1;
        ComPtr<ID3D12Resource> resource;
        check(device->CreateCommittedResource(
                  &heap, D3D12_HEAP_FLAG_NONE, &desc, state, clear_value, IID_PPV_ARGS(resource.GetAddressOf())),
              "CreateCommittedResource");
        return resource;
    }

    ComPtr<ID3D12Resource> allocate_buffer(
        std::size_t size, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state) const {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        desc.Width = size;
        desc.Height = 1;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        return allocate(desc, type, state);
    }

    UINT64 next_completion() const {
        check(queue_error, "D3D12 queue submission");
        if (sequence == std::numeric_limits<UINT64>::max() - 1) {
            throw std::overflow_error("D3D12 queue fence value exhausted");
        }
        return sequence + 1;
    }

    void execute(ID3D12CommandList* list) {
        ID3D12CommandList* lists[] = {list};
        queue->ExecuteCommandLists(1, lists);
    }

    void signal(UINT64 complete) {
        sequence = complete;
        queue_error = queue->Signal(fence.Get(), complete);
        check(queue_error, "Signal D3D12 queue fence");
    }

    void wait_for(UINT64 value) {
        auto completed = fence->GetCompletedValue();
        if (completed < value) {
            check(fence->SetEventOnCompletion(value, event.handle), "SetEventOnCompletion");
            if (WaitForSingleObject(event.handle, INFINITE) != WAIT_OBJECT_0) {
                throw std::runtime_error("Waiting for the D3D12 queue fence failed");
            }
            completed = fence->GetCompletedValue();
        }
        check(device->GetDeviceRemovedReason(), "D3D12 queue device status");
        if (completed < value || completed == std::numeric_limits<UINT64>::max()) {
            throw std::runtime_error("D3D12 queue fence did not report a valid completion");
        }
        if (copy_fence != 0 && copy_fence <= completed) {
            pending_copy_peer.Reset();
            pending_resource.Reset();
            copy_fence = 0;
        }
        if (blits) {
            blits->constants.retire(completed);
            if (blit_timestamps) {
                UINT64 ticks = 0;
                UINT64 draws = 0;
                for (UINT i = 0; i < BlitPipeline::slot_count; ++i) {
                    const auto slot_fence = blits->descriptors.slot_fence(i);
                    if (slot_fence != 0 && slot_fence <= completed) {
                        ticks += blit_timestamps->elapsed_ticks(i);
                        ++draws;
                    }
                }
                blit_timestamps->ticks += ticks;
                blit_timestamps->count += draws;
            }
            blits->descriptors.retire(completed);
        }
    }

    template <typename Record>
    void submit_transfer(const ComPtr<ID3D12Resource>& resource, const ComPtr<ID3D12Resource>& peer,
                         Record record, CopyCompletion completion = CopyCompletion::Completed) {
        const std::lock_guard lock(queue_mutex);
        const auto complete = next_completion();

        if (copy_fence != 0) {
            wait_for(copy_fence);
        }
        check(allocator->Reset(), "Reset command allocator");
        check(commands->Reset(allocator.Get(), nullptr), "Reset command list");
        record(commands.Get());
        check(commands->Close(), "Close transfer command list");

        pending_resource = resource;
        pending_copy_peer = peer;
        copy_fence = complete;
        execute(commands.Get());
        signal(complete);
        if (completion == CopyCompletion::Completed) {
            wait_for(complete);
        }
    }

    template <typename Record>
    void submit_copy(const ComPtr<ID3D12Resource>& resource, const ComPtr<ID3D12Resource>& staging,
                     D3D12_RESOURCE_STATES copy_state, Record record,
                     CopyCompletion completion = CopyCompletion::Completed,
                     UINT subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
        submit_transfer(resource, staging, [&](ID3D12GraphicsCommandList* list) {
            auto barrier = transition(resource.Get(), D3D12_RESOURCE_STATE_COMMON, copy_state, subresource);
            list->ResourceBarrier(1, &barrier);
            record(list);
            std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
            list->ResourceBarrier(1, &barrier);
        }, completion);
    }

    void ensure_blits_locked() {
        if (!blits) {
            blits = std::make_unique<BlitPipeline>(
                *device.Get(),
                allocate_buffer(BlitPipeline::upload_capacity, D3D12_HEAP_TYPE_UPLOAD,
                                D3D12_RESOURCE_STATE_GENERIC_READ),
                pipeline_library.Get(),
                has_initial_pipeline_library);
            blit_loaded_from_cache = blits->loaded_from_library;
        }
    }

    std::vector<std::byte> export_blit_pipeline_cache() {
        const std::lock_guard lock(queue_mutex);
        ensure_blits_locked();
        if (!pipeline_library) {
            return {};
        }
        const SIZE_T bytes = pipeline_library->GetSerializedSize();
        if (bytes == 0) {
            return {};
        }
        std::vector<std::byte> out(bytes);
        check(pipeline_library->Serialize(out.data(), out.size()), "Serialize ID3D12PipelineLibrary");
        return out;
    }

    HRESULT blit(const ComPtr<ID3D12Resource>& source, const ComPtr<ID3D12Resource>& target, UINT width, UINT height,
                 DXGI_FORMAT source_format, const BlitOptions& options, IDXGISwapChain3* swap_chain = nullptr,
                 UINT sync_interval = 0,
                 D3D12_RESOURCE_STATES source_before = D3D12_RESOURCE_STATE_COMMON,
                 D3D12_RESOURCE_STATES target_before = D3D12_RESOURCE_STATE_COMMON) {
        const std::lock_guard lock(queue_mutex);
        const auto complete = next_completion();
        ensure_blits_locked();
        wait_for(blits->descriptors.next_fence());
        const auto index = blits->descriptors.next_slot();
        const auto allocation = blits->constants.reserve(sizeof(options.color_multiplier), complete);
        if (!allocation) {
            throw std::logic_error("Blit constant ring still full after a descriptor slot retired");
        }
        try {
            blits->record(*device.Get(), index, source.Get(), target.Get(), width, height, source_format, options,
                          *allocation, blit_timestamps.get(), source_before, target_before);
            const std::array resources{source.Get(), target.Get()};
            blits->descriptors.commit(complete, resources);
        } catch (...) {
            blits->constants.cancel();
            throw;
        }
        blits->constants.commit();
        execute(blits->slots[index].commands.Get());
        const auto present_status = swap_chain ? swap_chain->Present(sync_interval, 0) : S_OK;
        signal(complete);
        return present_status;
    }

    std::uint64_t current_fence() const {
        const std::lock_guard lock(queue_mutex);
        return sequence;
    }

    std::uint64_t completed_fence() const {
        check(device->GetDeviceRemovedReason(), "D3D12 queue device status");
        return fence->GetCompletedValue();
    }

    void wait_fence(std::uint64_t value) {
        const std::lock_guard lock(queue_mutex);
        check(queue_error, "D3D12 queue submission");
        wait_for(std::min(value, sequence));
    }

    void submit_barriers(const std::vector<D3D12_RESOURCE_BARRIER>& barriers) {
        if (barriers.empty()) {
            return;
        }
        const std::lock_guard lock(queue_mutex);
        const auto complete = next_completion();
        if (copy_fence != 0) {
            wait_for(copy_fence);
        }
        check(allocator->Reset(), "Reset barrier command allocator");
        check(commands->Reset(allocator.Get(), nullptr), "Reset barrier command list");
        commands->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
        check(commands->Close(), "Close barrier command list");
        execute(commands.Get());
        signal(complete);
        wait_for(complete);
    }

    void wait_idle() {
        const std::lock_guard lock(queue_mutex);
        check(queue_error, "D3D12 queue submission");
        wait_for(sequence);
    }

    void enable_blit_gpu_timing() {
        const std::lock_guard lock(queue_mutex);
        if (blit_timestamps) {
            return;
        }
        check(queue_error, "D3D12 queue submission");
        wait_for(sequence);
        const auto bytes = BlitPipeline::slot_count * BlitTimestamps::bytes_per_draw;
        blit_timestamps = std::make_unique<BlitTimestamps>(*device.Get(), *queue.Get(), BlitPipeline::slot_count,
            allocate_buffer(bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST));
    }

    BlitGpuTiming take_blit_gpu_timing() {
        const std::lock_guard lock(queue_mutex);
        if (!blit_timestamps) {
            throw std::logic_error("Enable D3D12 blit GPU timing before collecting it");
        }
        check(queue_error, "D3D12 queue submission");
        wait_for(sequence);
        return blit_timestamps->take();
    }

    void copy_texture(const ComPtr<ID3D12Resource>& texture, const ComPtr<ID3D12Resource>& staging,
                      UINT mip, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint, D3D12_RESOURCE_STATES copy_state,
                      CopyCompletion completion = CopyCompletion::Completed) {
        D3D12_TEXTURE_COPY_LOCATION image{};
        image.pResource = texture.Get();
        image.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        image.SubresourceIndex = mip;
        D3D12_TEXTURE_COPY_LOCATION linear{};
        linear.pResource = staging.Get();
        linear.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        linear.PlacedFootprint = footprint;
        const bool upload = copy_state == D3D12_RESOURCE_STATE_COPY_DEST;
        submit_copy(texture, staging, copy_state, [&](ID3D12GraphicsCommandList* list) {
            list->CopyTextureRegion(upload ? &image : &linear, 0, 0, 0, upload ? &linear : &image, nullptr);
        }, completion, mip);
    }

    void copy_texture_region(
        const ComPtr<ID3D12Resource>& source, UINT source_mip, TextureRegion2D region,
        const ComPtr<ID3D12Resource>& destination, UINT destination_mip, UINT destination_x, UINT destination_y) {
        submit_transfer(source, destination, [&](ID3D12GraphicsCommandList* list) {
            std::array barriers{
                transition(source.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE, source_mip),
                transition(destination.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST,
                           destination_mip),
            };
            D3D12_TEXTURE_COPY_LOCATION from{};
            from.pResource = source.Get();
            from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            from.SubresourceIndex = source_mip;
            D3D12_TEXTURE_COPY_LOCATION to{};
            to.pResource = destination.Get();
            to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            to.SubresourceIndex = destination_mip;
            const D3D12_BOX box{region.x, region.y, 0, region.x + region.width, region.y + region.height, 1};
            list->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
            list->CopyTextureRegion(&to, destination_x, destination_y, 0, &from, &box);
            for (auto& barrier : barriers) {
                std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
            }
            list->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
        });
    }

    void copy_reinterpret(const ComPtr<ID3D12Resource>& source, UINT source_mip,
                          const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& source_fp,
                          const ComPtr<ID3D12Resource>& destination, UINT destination_mip,
                          const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& dest_fp,
                          std::size_t staging_bytes) {
        const auto staging = allocate_buffer(staging_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
        submit_transfer(source, destination, [&](ID3D12GraphicsCommandList* list) {
            const auto pre_src = transition(
                source.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE, source_mip);
            list->ResourceBarrier(1, &pre_src);

            D3D12_TEXTURE_COPY_LOCATION src_loc{};
            src_loc.pResource = source.Get();
            src_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            src_loc.SubresourceIndex = source_mip;
            D3D12_TEXTURE_COPY_LOCATION buf_write_loc{};
            buf_write_loc.pResource = staging.Get();
            buf_write_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            buf_write_loc.PlacedFootprint = source_fp;
            list->CopyTextureRegion(&buf_write_loc, 0, 0, 0, &src_loc, nullptr);

            const std::array mid{
                transition(staging.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE),
                transition(destination.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST,
                           destination_mip),
            };
            list->ResourceBarrier(static_cast<UINT>(mid.size()), mid.data());

            D3D12_TEXTURE_COPY_LOCATION buf_read_loc{};
            buf_read_loc.pResource = staging.Get();
            buf_read_loc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            buf_read_loc.PlacedFootprint = dest_fp;
            D3D12_TEXTURE_COPY_LOCATION dst_loc{};
            dst_loc.pResource = destination.Get();
            dst_loc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            dst_loc.SubresourceIndex = destination_mip;
            list->CopyTextureRegion(&dst_loc, 0, 0, 0, &buf_read_loc, nullptr);

            const std::array post{
                transition(source.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON, source_mip),
                transition(destination.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON,
                           destination_mip),
            };
            list->ResourceBarrier(static_cast<UINT>(post.size()), post.data());
        });
    }

    void clear_depth(const ComPtr<ID3D12Resource>& depth_target, float depth_value) {
        if (!clear_dsv_heap) {
            const D3D12_DESCRIPTOR_HEAP_DESC heap_desc{D3D12_DESCRIPTOR_HEAP_TYPE_DSV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
            check(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(clear_dsv_heap.GetAddressOf())),
                  "Create DSV clear heap");
        }
        D3D12_DEPTH_STENCIL_VIEW_DESC dsv{};
        dsv.Format = DXGI_FORMAT_D32_FLOAT;
        dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        const auto dsv_handle = clear_dsv_heap->GetCPUDescriptorHandleForHeapStart();
        device->CreateDepthStencilView(depth_target.Get(), &dsv, dsv_handle);
        submit_transfer(depth_target, depth_target, [&](ID3D12GraphicsCommandList* list) {
            const auto to_write = transition(
                depth_target.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_DEPTH_WRITE, 0);
            list->ResourceBarrier(1, &to_write);
            list->ClearDepthStencilView(dsv_handle, D3D12_CLEAR_FLAG_DEPTH, depth_value, 0, 0, nullptr);
            const auto to_common = transition(
                depth_target.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COMMON, 0);
            list->ResourceBarrier(1, &to_common);
        });
    }
};

struct Device::Buffer::Resource {
    std::shared_ptr<State> owner;
    ComPtr<ID3D12Resource> buffer;
    std::size_t size;
    mutable D3D12_RESOURCE_STATES current_state = D3D12_RESOURCE_STATE_COMMON;
};

struct Device::Texture2D::Resource {
    std::shared_ptr<State> owner;
    ComPtr<ID3D12Resource> texture;
    mutable std::vector<TextureSubresource> mips;
    TextureUsage usage{};
    TextureFormat format{};
};

struct Device::WindowSurface::Resource {
    std::shared_ptr<State> owner;
    ComPtr<IDXGISwapChain3> swap_chain;
    HWND window;
    DWORD thread;
    std::uint32_t width;
    std::uint32_t height;
};

Device::Buffer::Buffer(std::unique_ptr<Resource> resource) : resource_(std::move(resource)) {}
Device::Buffer::Buffer(Buffer&&) noexcept = default;
Device::Buffer& Device::Buffer::operator=(Buffer&&) noexcept = default;
Device::Buffer::~Buffer() = default;

std::size_t Device::Buffer::size() const noexcept {
    return resource_ ? resource_->size : 0;
}

Device::Texture2D::Texture2D(std::unique_ptr<Resource> resource) : resource_(std::move(resource)) {}
Device::Texture2D::Texture2D(Texture2D&&) noexcept = default;
Device::Texture2D& Device::Texture2D::operator=(Texture2D&&) noexcept = default;
Device::Texture2D::~Texture2D() = default;

Device::WindowSurface::WindowSurface(std::unique_ptr<Resource> resource) : resource_(std::move(resource)) {}
Device::WindowSurface::WindowSurface(WindowSurface&&) noexcept = default;
Device::WindowSurface& Device::WindowSurface::operator=(WindowSurface&&) noexcept = default;
Device::WindowSurface::~WindowSurface() = default;

Device::Device(Adapter adapter) : state_(std::make_shared<State>(adapter)) {}
Device::Device(Adapter adapter, std::span<const std::byte> initial_pipeline_cache)
    : state_(std::make_shared<State>(adapter, initial_pipeline_cache)) {}
Device::~Device() = default;

std::vector<std::byte> Device::export_blit_pipeline_cache() const {
    return state_->export_blit_pipeline_cache();
}

bool Device::used_cached_blit_pipeline() const noexcept {
    return state_->blit_loaded_from_cache;
}

std::wstring Device::adapter_name() const {
    return state_->adapter_info.canonical_name;
}

const AdapterInfo& Device::adapter_info() const noexcept {
    return state_->adapter_info;
}

LocalVideoMemory Device::local_video_memory() const {
    ComPtr<IDXGIAdapter3> adapter;
    check(state_->dxgi_adapter.As(&adapter), "Get DXGI video memory interface");
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    check(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info), "Query DXGI local video memory");
    return {info.Budget, info.CurrentUsage};
}

void Device::enable_blit_gpu_timing() const {
    state_->enable_blit_gpu_timing();
}

BlitGpuTiming Device::take_blit_gpu_timing() const {
    return state_->take_blit_gpu_timing();
}

void Device::enable_gpu_validation() {
    ComPtr<ID3D12Debug> debug;
    check(D3D12GetDebugInterface(IID_PPV_ARGS(debug.GetAddressOf())), "Get D3D12 Graphics Tools debug layer");
    ComPtr<ID3D12Debug1> gpu_validation;
    check(debug.As(&gpu_validation), "Get D3D12 GPU-based validation interface");
    debug->EnableDebugLayer();
    gpu_validation->SetEnableGPUBasedValidation(TRUE);
}

void Device::check_gpu_validation() const {
    wait_idle();
    ComPtr<ID3D12InfoQueue> queue;
    check(state_->device.As(&queue), "Get D3D12 debug message queue");
    if (queue->GetNumMessagesDiscardedByMessageCountLimit() != 0) {
        throw std::runtime_error("D3D12 debug message queue overflowed");
    }
    const auto count = queue->GetNumStoredMessagesAllowedByRetrievalFilter();
    std::vector<std::byte> storage;
    for (UINT64 i = 0; i < count; ++i) {
        SIZE_T size = 0;
        check(queue->GetMessage(i, nullptr, &size), "Get D3D12 debug message size");
        storage.resize(size);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
        check(queue->GetMessage(i, message, &size), "Get D3D12 debug message");
        if (message->Severity == D3D12_MESSAGE_SEVERITY_ERROR ||
            message->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION) {
            std::string_view detail(message->pDescription, message->DescriptionByteLength);
            if (!detail.empty() && detail.back() == '\0') {
                detail.remove_suffix(1);
            }
            throw std::runtime_error("D3D12 validation error " + std::to_string(message->ID) + ": " +
                                     std::string(detail));
        }
    }
}

FormatSupport Device::format_support(TextureFormat format) const {
    if (format == TextureFormat::D32Float) {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT ds{DXGI_FORMAT_D32_FLOAT, D3D12_FORMAT_SUPPORT1_NONE, D3D12_FORMAT_SUPPORT2_NONE};
        check(state_->device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &ds, sizeof(ds)),
              "CheckFeatureSupport(DXGI_FORMAT_D32_FLOAT)");
        D3D12_FEATURE_DATA_FORMAT_SUPPORT srv{DXGI_FORMAT_R32_FLOAT, D3D12_FORMAT_SUPPORT1_NONE, D3D12_FORMAT_SUPPORT2_NONE};
        check(state_->device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &srv, sizeof(srv)),
              "CheckFeatureSupport(DXGI_FORMAT_R32_FLOAT)");
        return FormatSupport{
            (srv.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE) != 0,
            false,
            (ds.Support1 & D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL) != 0,
            false,
        };
    }
    const auto info = describe_texture_format(format);
    D3D12_FEATURE_DATA_FORMAT_SUPPORT data{info.native, D3D12_FORMAT_SUPPORT1_NONE, D3D12_FORMAT_SUPPORT2_NONE};
    check(state_->device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &data, sizeof(data)),
          "CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT)");
    return FormatSupport{
        (data.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE) != 0,
        (data.Support1 & D3D12_FORMAT_SUPPORT1_RENDER_TARGET) != 0,
        (data.Support1 & D3D12_FORMAT_SUPPORT1_DEPTH_STENCIL) != 0,
        (data.Support1 & D3D12_FORMAT_SUPPORT1_TYPED_UNORDERED_ACCESS_VIEW) != 0,
    };
}

Device::Buffer Device::create_buffer(std::size_t bytes) const {
    if (bytes == 0) {
        throw std::invalid_argument("A GPU buffer must have a nonzero size");
    }
    return Buffer(std::make_unique<Buffer::Resource>(Buffer::Resource{
        state_, state_->allocate_buffer(bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON), bytes
    }));
}

const Device::Buffer::Resource& Device::check_range(
    const Buffer& buffer, std::size_t offset, std::size_t bytes) const {
    if (!buffer.resource_ || buffer.resource_->owner != state_) {
        throw std::invalid_argument("Buffer does not belong to this RHI device");
    }
    const auto& resource = *buffer.resource_;
    if (bytes == 0 || offset > resource.size || bytes > resource.size - offset) {
        throw std::out_of_range("Buffer transfer range is empty or out of bounds");
    }
    return resource;
}

void Device::upload(const Buffer& destination, std::size_t offset, std::span<const std::byte> bytes) const {
    const auto& resource = check_range(destination, offset, bytes.size());
    if (resource.current_state != D3D12_RESOURCE_STATE_COMMON) {
        transition_buffer(destination, ResourceState::Common);
    }
    const auto staging = state_->allocate_buffer(
        bytes.size(), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    const D3D12_RANGE no_reads{0, 0};
    void* mapped = nullptr;
    check(staging->Map(0, &no_reads, &mapped), "Map upload buffer");
    std::memcpy(mapped, bytes.data(), bytes.size());
    const D3D12_RANGE written{0, bytes.size()};
    staging->Unmap(0, &written);
    state_->submit_copy(resource.buffer, staging, D3D12_RESOURCE_STATE_COPY_DEST,
        [&](ID3D12GraphicsCommandList* list) {
            list->CopyBufferRegion(resource.buffer.Get(), offset, staging.Get(), 0, bytes.size());
        });
}

std::vector<std::byte> Device::readback(const Buffer& source, std::size_t offset, std::size_t bytes) const {
    const auto& resource = check_range(source, offset, bytes);
    if (resource.current_state != D3D12_RESOURCE_STATE_COMMON) {
        transition_buffer(source, ResourceState::Common);
    }
    std::vector<std::byte> result(bytes);
    const auto staging = state_->allocate_buffer(bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    state_->submit_copy(resource.buffer, staging, D3D12_RESOURCE_STATE_COPY_SOURCE,
        [&](ID3D12GraphicsCommandList* list) {
            list->CopyBufferRegion(staging.Get(), 0, resource.buffer.Get(), offset, bytes);
        });
    const D3D12_RANGE read{0, bytes};
    void* mapped = nullptr;
    check(staging->Map(0, &read, &mapped), "Map readback buffer");
    std::memcpy(result.data(), mapped, bytes);
    const D3D12_RANGE no_writes{0, 0};
    staging->Unmap(0, &no_writes);
    return result;
}

Device::Texture2D Device::create_rgba8_texture(
    std::uint32_t width, std::uint32_t height, TextureUsage usage) const {
    return create_texture2d(width, height, TextureFormat::Rgba8Unorm, usage);
}

Device::Texture2D Device::create_texture2d(
    std::uint32_t width, std::uint32_t height, TextureFormat format, TextureUsage usage,
    std::uint32_t mip_levels) const {
    constexpr auto max_dimension = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    if (width == 0 || height == 0 || width > max_dimension || height > max_dimension) {
        throw std::invalid_argument("Texture dimensions exceed the D3D12 limits");
    }
    const auto max_mips = static_cast<std::uint32_t>(std::bit_width(std::max(width, height)));
    if (mip_levels == 0 || mip_levels > max_mips) {
        throw std::invalid_argument("Texture mip count must fit its base extent");
    }
    const auto format_info = describe_texture_format(format);
    const auto block = format_info.block_extent;
    if (width % block || height % block || (block > 1 && usage != TextureUsage::Sampled)) {
        throw std::invalid_argument("BC1 textures require block-aligned dimensions and sampled usage");
    }
    if ((format == TextureFormat::D32Float) != (usage == TextureUsage::DepthStencil)) {
        throw std::invalid_argument("D32Float requires DepthStencil usage and DepthStencil requires D32Float");
    }
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = static_cast<UINT16>(mip_levels);
    desc.Format = format_info.native;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    if (usage == TextureUsage::RenderTarget) {
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    } else if (usage == TextureUsage::DepthStencil) {
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
    }

    D3D12_RESOURCE_DESC footprint_desc = desc;
    if (format == TextureFormat::D32Float) {
        footprint_desc.Format = DXGI_FORMAT_R32_FLOAT;
    }

    auto resource = std::make_unique<Texture2D::Resource>();
    resource->mips.resize(mip_levels);
    for (UINT mip = 0; mip < mip_levels; ++mip) {
        auto& layout = resource->mips[mip];
        layout.width = std::max(1u, width >> mip);
        layout.height = std::max(1u, height >> mip);
        const auto block_rows = blocks_for(layout.height, block);
        UINT64 row_bytes = 0;
        UINT64 staging_bytes = 0;
        state_->device->GetCopyableFootprints(
            &footprint_desc, mip, 1, 0, &layout.footprint, &layout.rows, &row_bytes, &staging_bytes);
        if (layout.rows != block_rows ||
            row_bytes != blocks_for(layout.width, block) * format_info.bytes_per_block ||
            row_bytes > std::numeric_limits<std::size_t>::max() / block_rows ||
            staging_bytes == 0 || staging_bytes == UINT64_MAX ||
            staging_bytes > std::numeric_limits<std::size_t>::max()) {
            throw std::runtime_error("D3D12 returned an invalid texture mip footprint");
        }
        layout.row_bytes = static_cast<std::size_t>(row_bytes);
        layout.staging_bytes = static_cast<std::size_t>(staging_bytes);
    }
    resource->owner = state_;
    D3D12_CLEAR_VALUE depth_clear{};
    const D3D12_CLEAR_VALUE* clear_ptr = nullptr;
    if (usage == TextureUsage::DepthStencil) {
        depth_clear.Format = DXGI_FORMAT_D32_FLOAT;
        depth_clear.DepthStencil = {1.0f, 0};
        clear_ptr = &depth_clear;
    }
    resource->texture = state_->allocate(desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, clear_ptr);
    resource->usage = usage;
    resource->format = format;
    return Texture2D(std::move(resource));
}

const Device::Texture2D::Resource& Device::check_texture(const Texture2D& texture) const {
    if (!texture.resource_ || texture.resource_->owner != state_) {
        throw std::invalid_argument("Texture does not belong to this RHI device");
    }
    return *texture.resource_;
}

void Device::upload(const Texture2D& destination, std::span<const std::byte> pixels, std::uint32_t mip) const {
    const auto& texture = check_texture(destination);
    const auto& layout = texture.mips.at(mip);
    if (pixels.size() != layout.rows * layout.row_bytes) {
        throw std::invalid_argument("Tightly packed texture upload size must match the dimensions and format");
    }
    upload_texture_rows(texture, pixels.data(), layout.row_bytes, true, mip);
}

void Device::upload(const Texture2D& destination, const LinearRgba8View& pixels) const {
    upload_texture(check_texture(destination), pixels, true);
}

void Device::enqueue_upload(const Texture2D& destination, const LinearRgba8View& pixels) const {
    upload_texture(check_texture(destination), pixels, false);
}

void Device::upload_texture(const Texture2D::Resource& texture, const LinearRgba8View& pixels,
                            bool synchronous) const {
    if (texture.format != TextureFormat::Rgba8Unorm && texture.format != TextureFormat::Rgba8Srgb) {
        throw std::invalid_argument("A linear RGBA8 view requires an RGBA8 destination format");
    }
    const auto& base = texture.mips.front();
    if (pixels.width() != base.width || pixels.height() != base.height) {
        throw std::invalid_argument("RGBA8 upload source dimensions must match the destination");
    }
    upload_texture_rows(texture, pixels.row(0).data(), pixels.row_pitch(), synchronous, 0);
}

void Device::upload_texture_rows(const Texture2D::Resource& texture, const std::byte* pixels,
                                 std::size_t source_pitch, bool synchronous, std::uint32_t mip) const {
    auto& layout = texture.mips[mip];
    if (layout.current_state != D3D12_RESOURCE_STATE_COMMON) {
        state_->submit_barriers({transition(
            texture.texture.Get(), layout.current_state, D3D12_RESOURCE_STATE_COMMON, mip)});
        layout.current_state = D3D12_RESOURCE_STATE_COMMON;
    }
    const auto staging = state_->allocate_buffer(
        layout.staging_bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    const D3D12_RANGE no_reads{0, 0};
    void* mapped = nullptr;
    check(staging->Map(0, &no_reads, &mapped), "Map texture upload buffer");
    auto* rows = static_cast<std::byte*>(mapped) + static_cast<std::size_t>(layout.footprint.Offset);
    const std::size_t pitch = layout.footprint.Footprint.RowPitch;
    for (UINT row = 0; row < layout.rows; ++row) {
        std::memcpy(rows + row * pitch, pixels + row * source_pitch, layout.row_bytes);
    }
    const D3D12_RANGE written{0, layout.staging_bytes};
    staging->Unmap(0, &written);
    state_->copy_texture(texture.texture, staging, mip, layout.footprint, D3D12_RESOURCE_STATE_COPY_DEST,
                         synchronous ? CopyCompletion::Completed : CopyCompletion::Submitted);
}

std::vector<std::byte> Device::readback(const Texture2D& source, std::uint32_t mip) const {
    const auto& texture = check_texture(source);
    auto& layout = texture.mips.at(mip);
    if (layout.current_state != D3D12_RESOURCE_STATE_COMMON) {
        state_->submit_barriers({transition(
            texture.texture.Get(), layout.current_state, D3D12_RESOURCE_STATE_COMMON, mip)});
        layout.current_state = D3D12_RESOURCE_STATE_COMMON;
    }
    std::vector<std::byte> pixels(layout.rows * layout.row_bytes);
    const auto staging = state_->allocate_buffer(
        layout.staging_bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    state_->copy_texture(texture.texture, staging, mip, layout.footprint, D3D12_RESOURCE_STATE_COPY_SOURCE);
    const D3D12_RANGE read{0, layout.staging_bytes};
    void* mapped = nullptr;
    check(staging->Map(0, &read, &mapped), "Map texture readback buffer");
    const auto* rows = static_cast<const std::byte*>(mapped) + static_cast<std::size_t>(layout.footprint.Offset);
    const std::size_t pitch = layout.footprint.Footprint.RowPitch;
    for (UINT row = 0; row < layout.rows; ++row) {
        std::memcpy(pixels.data() + row * layout.row_bytes, rows + row * pitch, layout.row_bytes);
    }
    const D3D12_RANGE no_writes{0, 0};
    staging->Unmap(0, &no_writes);
    return pixels;
}

void Device::copy_texture_region(const Texture2D& source, TextureRegion2D region,
                                 const Texture2D& destination, std::uint32_t destination_x,
                                 std::uint32_t destination_y, std::uint32_t source_mip,
                                 std::uint32_t destination_mip) const {
    const auto& input = check_texture(source);
    const auto& output = check_texture(destination);
    if ((&input == &output && source_mip == destination_mip) || input.format != output.format) {
        throw std::invalid_argument("Texture region copy requires distinct subresources of the same format");
    }
    auto& from = input.mips.at(source_mip);
    auto& to = output.mips.at(destination_mip);
    if (from.current_state != D3D12_RESOURCE_STATE_COMMON ||
        to.current_state != D3D12_RESOURCE_STATE_COMMON) {
        std::vector<D3D12_RESOURCE_BARRIER> norm;
        if (from.current_state != D3D12_RESOURCE_STATE_COMMON) {
            norm.push_back(transition(input.texture.Get(), from.current_state, D3D12_RESOURCE_STATE_COMMON, source_mip));
        }
        if (to.current_state != D3D12_RESOURCE_STATE_COMMON) {
            norm.push_back(transition(output.texture.Get(), to.current_state, D3D12_RESOURCE_STATE_COMMON, destination_mip));
        }
        state_->submit_barriers(norm);
        from.current_state = D3D12_RESOURCE_STATE_COMMON;
        to.current_state = D3D12_RESOURCE_STATE_COMMON;
    }
    const auto block = describe_texture_format(input.format).block_extent;
    const TextureRegion2D target{destination_x, destination_y, region.width, region.height};
    if (!fits(region, blocks_for(from.width, block) * block, blocks_for(from.height, block) * block) ||
        !fits(target, blocks_for(to.width, block) * block, blocks_for(to.height, block) * block)) {
        throw std::out_of_range("Texture copy region lies outside its source or destination");
    }
    if (region.x % block || region.y % block || region.width % block || region.height % block ||
        destination_x % block || destination_y % block) {
        throw std::invalid_argument("BC1 copy coordinates and extents must be block aligned");
    }
    state_->copy_texture_region(input.texture, source_mip, region, output.texture, destination_mip,
                                destination_x, destination_y);
}

void Device::copy_reinterpret(const Texture2D& source, const Texture2D& destination,
                              std::uint32_t source_mip, std::uint32_t destination_mip) const {
    const auto& input = check_texture(source);
    const auto& output = check_texture(destination);
    if (&input == &output && source_mip == destination_mip) {
        throw std::invalid_argument("Reinterpret copy requires distinct subresources");
    }
    auto& from = input.mips.at(source_mip);
    auto& to = output.mips.at(destination_mip);
    if (from.current_state != D3D12_RESOURCE_STATE_COMMON ||
        to.current_state != D3D12_RESOURCE_STATE_COMMON) {
        std::vector<D3D12_RESOURCE_BARRIER> norm;
        if (from.current_state != D3D12_RESOURCE_STATE_COMMON) {
            norm.push_back(transition(input.texture.Get(), from.current_state, D3D12_RESOURCE_STATE_COMMON, source_mip));
        }
        if (to.current_state != D3D12_RESOURCE_STATE_COMMON) {
            norm.push_back(transition(output.texture.Get(), to.current_state, D3D12_RESOURCE_STATE_COMMON, destination_mip));
        }
        state_->submit_barriers(norm);
        from.current_state = D3D12_RESOURCE_STATE_COMMON;
        to.current_state = D3D12_RESOURCE_STATE_COMMON;
    }
    const auto src_info = describe_texture_format(input.format);
    const auto dst_info = describe_texture_format(output.format);
    if (src_info.block_extent != 1U || dst_info.block_extent != 1U ||
        src_info.bytes_per_block != dst_info.bytes_per_block ||
        from.width != to.width || from.height != to.height ||
        from.footprint.Footprint.RowPitch != to.footprint.Footprint.RowPitch) {
        throw std::invalid_argument("Reinterpret copy requires matching extent, blockless format, and byte size");
    }
    const std::size_t staging_bytes = std::max(from.staging_bytes, to.staging_bytes);
    state_->copy_reinterpret(input.texture, source_mip, from.footprint,
                             output.texture, destination_mip, to.footprint, staging_bytes);
}

void Device::clear_depth(const Texture2D& depth_target, float depth) const {
    const auto& target = check_texture(depth_target);
    if (target.usage != TextureUsage::DepthStencil || target.format != TextureFormat::D32Float) {
        throw std::invalid_argument("clear_depth requires a D32Float DepthStencil texture");
    }
    if (target.mips.front().current_state != D3D12_RESOURCE_STATE_COMMON) {
        state_->submit_barriers({transition(
            target.texture.Get(), target.mips.front().current_state, D3D12_RESOURCE_STATE_COMMON, 0)});
        target.mips.front().current_state = D3D12_RESOURCE_STATE_COMMON;
    }
    state_->clear_depth(target.texture, depth);
}

void Device::blit(const Texture2D& source, const Texture2D& destination, const BlitOptions& options) const {
    const auto& input = check_texture(source);
    const auto& output = check_texture(destination);
    if (!is_blit_source_format(input.format) || output.format != TextureFormat::Rgba8Unorm) {
        throw std::invalid_argument("Blit requires a supported color or BCn source and an RGBA8 UNORM destination");
    }
    if (options.source_mip >= input.mips.size()) {
        throw std::invalid_argument("Blit source mip exceeds the texture mip chain");
    }
    auto& from = input.mips[options.source_mip];
    auto& to = output.mips.front();
    if (&input == &output || output.usage != TextureUsage::RenderTarget ||
        from.width != to.width || from.height != to.height) {
        throw std::invalid_argument("Blit requires distinct, equally sized textures and a render target destination");
    }
    state_->blit(input.texture, output.texture, from.width, from.height, from.footprint.Footprint.Format, options,
                 nullptr, 0, from.current_state, to.current_state);
    from.current_state = D3D12_RESOURCE_STATE_COMMON;
    to.current_state = D3D12_RESOURCE_STATE_COMMON;
}

Device::WindowSurface Device::create_window_surface(void* hwnd, std::uint32_t width, std::uint32_t height) const {
    const auto window = static_cast<HWND>(hwnd);
    const auto thread = GetWindowThreadProcessId(window, nullptr);
    constexpr auto max_dimension = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    if (thread == 0 || thread != GetCurrentThreadId() || width == 0 || height == 0 ||
        width > max_dimension || height > max_dimension) {
        throw std::invalid_argument("A window surface requires a live HWND on this thread and supported dimensions");
    }

    ComPtr<IDXGIFactory2> factory;
    check(state_->dxgi_adapter->GetParent(IID_PPV_ARGS(factory.GetAddressOf())), "Get DXGI swap-chain factory");
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = width;
    desc.Height = height;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    ComPtr<IDXGISwapChain1> native_surface;
    check(factory->CreateSwapChainForHwnd(state_->queue.Get(), window, &desc, nullptr, nullptr,
              native_surface.GetAddressOf()), "Create D3D12 window swap chain");
    auto surface = std::make_unique<WindowSurface::Resource>();
    check(native_surface.As(&surface->swap_chain), "Get DXGI swap chain back-buffer index interface");
    surface->owner = state_;
    surface->window = window;
    surface->thread = thread;
    surface->width = width;
    surface->height = height;
    return WindowSurface(std::move(surface));
}

PresentStatus Device::present(const WindowSurface& surface, const Texture2D& source, std::uint32_t sync_interval) const {
    if (!surface.resource_ || surface.resource_->owner != state_) {
        throw std::invalid_argument("Window surface does not belong to this RHI device");
    }
    const auto& output = *surface.resource_;
    if (output.thread != GetCurrentThreadId() || !IsWindow(output.window) || sync_interval > 4) {
        throw std::invalid_argument("Present requires the live window on its thread and a sync interval of 0 to 4");
    }
    const auto& input = check_texture(source);
    auto& base = input.mips.front();
    if (input.format != TextureFormat::Rgba8Unorm || base.width != output.width || base.height != output.height) {
        throw std::invalid_argument("Present requires an RGBA8 UNORM source matching the window surface");
    }

    ComPtr<ID3D12Resource> target;
    const auto index = output.swap_chain->GetCurrentBackBufferIndex();
    check(output.swap_chain->GetBuffer(index, IID_PPV_ARGS(target.GetAddressOf())), "Get current swap-chain buffer");
    const auto status = state_->blit(input.texture, target, output.width, output.height,
                                    DXGI_FORMAT_R8G8B8A8_UNORM, {}, output.swap_chain.Get(), sync_interval,
                                    base.current_state, D3D12_RESOURCE_STATE_COMMON);
    base.current_state = D3D12_RESOURCE_STATE_COMMON;
    check(status, "Present D3D12 window surface");
    return status == DXGI_STATUS_OCCLUDED ? PresentStatus::Occluded : PresentStatus::Submitted;
}

std::uint64_t Device::current_fence() const noexcept {
    return state_->current_fence();
}

std::uint64_t Device::completed_fence() const {
    return state_->completed_fence();
}

void Device::wait_fence(std::uint64_t value) const {
    state_->wait_fence(value);
}

void Device::transition_texture(const Texture2D& texture, ResourceState new_state, std::uint32_t mip) const {
    const TextureBarrier single{&texture, new_state, mip};
    transition_barriers(std::span<const TextureBarrier>(&single, 1U), {});
}

void Device::transition_buffer(const Buffer& buffer, ResourceState new_state) const {
    const BufferBarrier single{&buffer, new_state};
    transition_barriers({}, std::span<const BufferBarrier>(&single, 1U));
}

void Device::transition_barriers(std::span<const TextureBarrier> textures,
                                 std::span<const BufferBarrier> buffers) const {
    std::vector<D3D12_RESOURCE_BARRIER> barriers;
    barriers.reserve(textures.size() + buffers.size());
    struct PendingTexUpdate {
        const Texture2D::Resource* res;
        UINT mip_begin;
        UINT mip_end;
        D3D12_RESOURCE_STATES after;
    };
    struct PendingBufUpdate {
        const Buffer::Resource* res;
        D3D12_RESOURCE_STATES after;
    };
    std::vector<PendingTexUpdate> tex_updates;
    std::vector<PendingBufUpdate> buf_updates;

    for (const auto& tb : textures) {
        if (!tb.texture) {
            throw std::invalid_argument("Null texture pointer in transition_barriers");
        }
        const auto& tex = check_texture(*tb.texture);
        const D3D12_RESOURCE_STATES after = to_d3d12_state(tb.state);
        if ((after == D3D12_RESOURCE_STATE_RENDER_TARGET && tex.usage != TextureUsage::RenderTarget) ||
            ((after == D3D12_RESOURCE_STATE_DEPTH_WRITE || after == D3D12_RESOURCE_STATE_DEPTH_READ) &&
             tex.usage != TextureUsage::DepthStencil)) {
            throw std::invalid_argument("Incompatible D3D12 resource state transition for texture usage");
        }
        if (tb.mip == kAllMips) {
            bool all_same = true;
            const auto first_state = tex.mips.front().current_state;
            for (const auto& m : tex.mips) {
                if (m.current_state != first_state) {
                    all_same = false;
                    break;
                }
            }
            if (all_same) {
                if (first_state != after) {
                    barriers.push_back(transition(tex.texture.Get(), first_state, after, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES));
                    tex_updates.push_back({&tex, 0U, static_cast<UINT>(tex.mips.size()), after});
                }
            } else {
                for (UINT m = 0; m < tex.mips.size(); ++m) {
                    if (tex.mips[m].current_state != after) {
                        barriers.push_back(transition(tex.texture.Get(), tex.mips[m].current_state, after, m));
                        tex_updates.push_back({&tex, m, m + 1U, after});
                    }
                }
            }
        } else {
            if (tb.mip >= tex.mips.size()) {
                throw std::out_of_range("Texture barrier mip index out of range");
            }
            if (tex.mips[tb.mip].current_state != after) {
                barriers.push_back(transition(tex.texture.Get(), tex.mips[tb.mip].current_state, after, tb.mip));
                tex_updates.push_back({&tex, tb.mip, tb.mip + 1U, after});
            }
        }
    }

    for (const auto& bb : buffers) {
        if (!bb.buffer) {
            throw std::invalid_argument("Null buffer pointer in transition_barriers");
        }
        if (!bb.buffer->resource_ || bb.buffer->resource_->owner != state_) {
            throw std::invalid_argument("Buffer does not belong to this RHI device");
        }
        const auto& buf = *bb.buffer->resource_;
        const D3D12_RESOURCE_STATES after = to_d3d12_state(bb.state);
        if (after == D3D12_RESOURCE_STATE_RENDER_TARGET || after == D3D12_RESOURCE_STATE_DEPTH_WRITE ||
            after == D3D12_RESOURCE_STATE_DEPTH_READ) {
            throw std::invalid_argument("Incompatible D3D12 resource state transition for buffer");
        }
        if (buf.current_state != after) {
            barriers.push_back(transition(buf.buffer.Get(), buf.current_state, after, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES));
            buf_updates.push_back({&buf, after});
        }
    }

    state_->submit_barriers(barriers);
    for (const auto& u : tex_updates) {
        for (UINT m = u.mip_begin; m < u.mip_end; ++m) {
            u.res->mips[m].current_state = u.after;
        }
    }
    for (const auto& u : buf_updates) {
        u.res->current_state = u.after;
    }
}

void Device::wait_idle() const {
    state_->wait_idle();
}

} // namespace project6::rhi

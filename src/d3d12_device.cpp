#include "project6/rhi.hpp"
#include "d3d12_copy_test_hooks.hpp"

#include <chrono>
#include "project6/constant_ring.hpp"
#include "project6/d3d12_root_signature.hpp"
#include "project6/pipeline_cache.hpp"
#include "project6/memory_contracts.hpp"
#include "project6/vram_manager.hpp"
#include "d3d12_descriptor_pool.hpp"
#include "d3d12_descriptor_slots.hpp"

#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <psapi.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <filesystem>
#include <bit>
#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <limits>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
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

D3D12_HEAP_FLAGS heap_flags_for(HeapKind kind, D3D12_RESOURCE_HEAP_TIER tier) noexcept {
    if (tier >= D3D12_RESOURCE_HEAP_TIER_2) {
        return D3D12_HEAP_FLAG_NONE;
    }
    switch (kind) {
    case HeapKind::Buffers: return D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
    case HeapKind::NonRtDsTextures: return D3D12_HEAP_FLAG_ALLOW_ONLY_NON_RT_DS_TEXTURES;
    case HeapKind::RtDsTextures: return D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES;
    }
    return D3D12_HEAP_FLAG_NONE;
}

FormatInfo describe_texture_format(TextureFormat format) {
    switch (format) {
    case TextureFormat::Rgba8Unorm: return {DXGI_FORMAT_R8G8B8A8_UNORM, 4};
    case TextureFormat::Rgba8Srgb: return {DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, 4};
    case TextureFormat::Rgba8Typeless: return {DXGI_FORMAT_R8G8B8A8_TYPELESS, 4};
    case TextureFormat::Bgra8Unorm: return {DXGI_FORMAT_B8G8R8A8_UNORM, 4};
    case TextureFormat::Bgra8Srgb: return {DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, 4};
    case TextureFormat::R8Unorm: return {DXGI_FORMAT_R8_UNORM, 1};
    case TextureFormat::R8Typeless: return {DXGI_FORMAT_R8_TYPELESS, 1};
    case TextureFormat::Rg8Unorm: return {DXGI_FORMAT_R8G8_UNORM, 2};
    case TextureFormat::Rg8Typeless: return {DXGI_FORMAT_R8G8_TYPELESS, 2};
    case TextureFormat::R16Float: return {DXGI_FORMAT_R16_FLOAT, 2};
    case TextureFormat::Rg16Float: return {DXGI_FORMAT_R16G16_FLOAT, 4};
    case TextureFormat::R32Float: return {DXGI_FORMAT_R32_FLOAT, 4};
    case TextureFormat::R32Uint: return {DXGI_FORMAT_R32_UINT, 4};
    case TextureFormat::R9G9B9E5SharedExp: return {DXGI_FORMAT_R9G9B9E5_SHAREDEXP, 4};
    case TextureFormat::D32Float: return {DXGI_FORMAT_R32_TYPELESS, 4};
    case TextureFormat::Rgba16Float: return {DXGI_FORMAT_R16G16B16A16_FLOAT, 8};
    case TextureFormat::Rgba32Float: return {DXGI_FORMAT_R32G32B32A32_FLOAT, 16};
    case TextureFormat::Bc1Unorm: return {DXGI_FORMAT_BC1_UNORM, 8, 4};
    case TextureFormat::Bc1Srgb: return {DXGI_FORMAT_BC1_UNORM_SRGB, 8, 4};
    case TextureFormat::Bc1Typeless: return {DXGI_FORMAT_BC1_TYPELESS, 8, 4};
    case TextureFormat::Bc3Unorm: return {DXGI_FORMAT_BC3_UNORM, 16, 4};
    case TextureFormat::Bc3Srgb: return {DXGI_FORMAT_BC3_UNORM_SRGB, 16, 4};
    case TextureFormat::Bc3Typeless: return {DXGI_FORMAT_BC3_TYPELESS, 16, 4};
    case TextureFormat::Bc4Unorm: return {DXGI_FORMAT_BC4_UNORM, 8, 4};
    case TextureFormat::Bc4Snorm: return {DXGI_FORMAT_BC4_SNORM, 8, 4};
    case TextureFormat::Bc4Typeless: return {DXGI_FORMAT_BC4_TYPELESS, 8, 4};
    case TextureFormat::Bc5Unorm: return {DXGI_FORMAT_BC5_UNORM, 16, 4};
    case TextureFormat::Bc5Snorm: return {DXGI_FORMAT_BC5_SNORM, 16, 4};
    case TextureFormat::Bc5Typeless: return {DXGI_FORMAT_BC5_TYPELESS, 16, 4};
    case TextureFormat::Bc6hUf16: return {DXGI_FORMAT_BC6H_UF16, 16, 4};
    case TextureFormat::Bc6hSf16: return {DXGI_FORMAT_BC6H_SF16, 16, 4};
    case TextureFormat::Bc6hTypeless: return {DXGI_FORMAT_BC6H_TYPELESS, 16, 4};
    case TextureFormat::Bc7Unorm: return {DXGI_FORMAT_BC7_UNORM, 16, 4};
    case TextureFormat::Bc7Srgb: return {DXGI_FORMAT_BC7_UNORM_SRGB, 16, 4};
    case TextureFormat::Bc7Typeless: return {DXGI_FORMAT_BC7_TYPELESS, 16, 4};
    }
    throw std::invalid_argument("Unsupported texture format");
}

bool is_blit_source_format(TextureFormat format) noexcept {
    switch (format) {
    case TextureFormat::Rgba8Unorm:
    case TextureFormat::Rgba8Srgb:
    case TextureFormat::Bgra8Unorm:
    case TextureFormat::Bgra8Srgb:
    case TextureFormat::R8Unorm:
    case TextureFormat::Rg8Unorm:
    case TextureFormat::R16Float:
    case TextureFormat::Rg16Float:
    case TextureFormat::R9G9B9E5SharedExp:
    case TextureFormat::D32Float:
    case TextureFormat::Rgba16Float:
    case TextureFormat::Bc1Unorm:
    case TextureFormat::Bc1Srgb:
    case TextureFormat::Bc3Unorm:
    case TextureFormat::Bc3Srgb:
    case TextureFormat::Bc4Unorm:
    case TextureFormat::Bc4Snorm:
    case TextureFormat::Bc5Unorm:
    case TextureFormat::Bc5Snorm:
    case TextureFormat::Bc6hUf16:
    case TextureFormat::Bc6hSf16:
    case TextureFormat::Bc7Unorm:
    case TextureFormat::Bc7Srgb:
        return true;
    case TextureFormat::Rgba8Typeless:
    case TextureFormat::R8Typeless:
    case TextureFormat::Rg8Typeless:
    case TextureFormat::Bc1Typeless:
    case TextureFormat::Bc3Typeless:
    case TextureFormat::Bc4Typeless:
    case TextureFormat::Bc5Typeless:
    case TextureFormat::Bc6hTypeless:
    case TextureFormat::Bc7Typeless:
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

ComPtr<IDXGIAdapter1> dxgi_adapter_for_luid(LUID luid) {
    ComPtr<IDXGIFactory4> factory;
    check(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())), "CreateDXGIFactory1 for adopted LUID");
    ComPtr<IDXGIAdapter1> adapter;
    const auto status = factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(adapter.GetAddressOf()));
    if (status == DXGI_ERROR_NOT_FOUND) {
        throw std::invalid_argument("Adopted D3D12 device reports an adapter LUID absent from DXGI");
    }
    check(status, "EnumAdapterByLuid");
    return adapter;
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
    detail::D3D12DescriptorSlots descriptors;
    ComPtr<ID3D12DescriptorHeap> rtvs;
    ComPtr<ID3D12Resource> upload;
    ConstantRing constants{upload_capacity};
    std::byte* mapped_constants = nullptr;
    UINT rtv_stride;
    bool loaded_from_library = false;
    // The driver borrows these bytes until the library is released.
    std::vector<std::byte> library_storage;
    ComPtr<ID3D12PipelineLibrary> library;
    std::filesystem::path cache_path;
    PipelineCacheKey cache_key{};
    PipelineCacheStatus cache_status = PipelineCacheStatus::Disabled;
    std::uint64_t cache_hits = 0;
    std::uint64_t cache_misses = 0;
    std::uint64_t cache_rebuilds = 0;
    std::size_t cache_blob_bytes = 0;
    bool cache_stored = false;
    bool loaded_from_disk = false;
    std::array<Slot, slot_count> slots;

    struct CacheConfig {
        std::filesystem::path path;
        std::span<const std::byte> initial_blob;
        std::uint32_t adapter_vendor_id = 0;
        std::uint32_t adapter_device_id = 0;
        std::uint32_t adapter_subsystem_id = 0;
        bool enabled = true;
    };

    BlitPipeline(ID3D12Device& device, ComPtr<ID3D12Resource> constant_upload,
                 const CacheConfig& cache)
        : descriptors(device, slot_count, views_per_slot, 0), upload(std::move(constant_upload)),
          rtv_stride(device.GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV)) {
        create_pipeline(device, cache);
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

    void record(ID3D12Device& device, UINT index, D3D12_CPU_DESCRIPTOR_HANDLE srv,
                ID3D12Resource* source, ID3D12Resource* target, UINT width, UINT height,
                const BlitOptions& options, const ConstantAllocation& allocation,
                const BlitTimestamps* timestamps,
                D3D12_RESOURCE_STATES source_before = D3D12_RESOURCE_STATE_COMMON,
                D3D12_RESOURCE_STATES target_before = D3D12_RESOURCE_STATE_COMMON) const {
        // The SRV is owned and versioned by the device descriptor pool; this ring slot only borrows
        // it for one submission and the pool recycles it after that submission's fence completes.
        device.CopyDescriptorsSimple(1U, descriptors.resource_cpu(index, 0), srv,
                                     D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        std::memcpy(mapped_constants + allocation.offset, options.color_multiplier.data(),
                    sizeof(options.color_multiplier));
        const D3D12_CONSTANT_BUFFER_VIEW_DESC cbv{
            upload->GetGPUVirtualAddress() + allocation.offset, static_cast<UINT>(allocation.size)
        };
        device.CreateConstantBufferView(&cbv, descriptors.resource_cpu(index, 1));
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

    void create_pipeline(ID3D12Device& device, const CacheConfig& cache) {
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
        PipelineCacheParts key_parts;
        key_parts.root_signature = {
            reinterpret_cast<const std::byte*>(serialized.data()), serialized.size()};
        key_parts.vertex_shader = {static_cast<const std::byte*>(vertex->GetBufferPointer()),
                                   vertex->GetBufferSize()};
        key_parts.pixel_shader = {static_cast<const std::byte*>(pixel->GetBufferPointer()),
                                  pixel->GetBufferSize()};
        key_parts.render_target_format = static_cast<std::uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM);
        key_parts.sample_count = 1U;
        key_parts.adapter_vendor_id = cache.adapter_vendor_id;
        key_parts.adapter_device_id = cache.adapter_device_id;
        key_parts.adapter_subsystem_id = cache.adapter_subsystem_id;
        key_parts.name = "project6_blit_rgba8";
        cache_key = compute_pipeline_cache_key(key_parts);
        cache_path = cache.path;

        bool library_from_blob = false;
        if (!cache.enabled) {
            cache_status = PipelineCacheStatus::Disabled;
        } else {
            std::vector<std::byte> candidate;
            bool have_candidate = false;
            // An explicitly supplied cache is authoritative: if it is rejected the device compiles
            // fresh instead of silently loading unrelated on-disk state.
            const bool has_seed = !cache.initial_blob.empty();
            if (has_seed) {
                auto decoded = decode_pipeline_cache(cache.initial_blob, cache_key);
                cache_status = decoded.status;
                if (decoded.status == PipelineCacheStatus::Loaded) {
                    candidate = std::move(decoded.blob);
                    have_candidate = true;
                }
            }
            if (!have_candidate && !has_seed && !cache.path.empty()) {
                auto loaded = load_pipeline_cache_file(cache.path, cache_key);
                if (loaded.status == PipelineCacheStatus::Loaded) {
                    candidate = std::move(loaded.blob);
                    have_candidate = true;
                    loaded_from_disk = true;
                    cache_status = PipelineCacheStatus::Loaded;
                } else if (cache_status != PipelineCacheStatus::Corrupt &&
                           cache_status != PipelineCacheStatus::VersionMismatch &&
                           cache_status != PipelineCacheStatus::KeyMismatch) {
                    cache_status = loaded.status;
                }
            } else if (!have_candidate && cache_status == PipelineCacheStatus::Disabled) {
                cache_status = PipelineCacheStatus::Missing;
            }
            if (have_candidate) {
                ComPtr<ID3D12Device1> device1;
                if (SUCCEEDED(device.QueryInterface(IID_PPV_ARGS(device1.GetAddressOf())))) {
                    library_storage = std::move(candidate);
                    // A stale driver blob is an expected cache miss. Keep all other validation messages.
                    static std::mutex library_validation_mutex;
                    const std::lock_guard validation_lock(library_validation_mutex);
                    ComPtr<ID3D12InfoQueue> info;
                    auto invalid_blob = D3D12_MESSAGE_ID_CREATEPIPELINELIBRARY_INVALIDLIBRARYBLOB;
                    D3D12_INFO_QUEUE_FILTER filter{};
                    filter.DenyList.NumIDs = 1;
                    filter.DenyList.pIDList = &invalid_blob;
                    const bool filtered = SUCCEEDED(device.QueryInterface(IID_PPV_ARGS(info.GetAddressOf()))) &&
                                          SUCCEEDED(info->PushStorageFilter(&filter));
                    const HRESULT created = device1->CreatePipelineLibrary(
                        library_storage.data(), library_storage.size(), IID_PPV_ARGS(library.GetAddressOf()));
                    if (filtered) {
                        info->PopStorageFilter();
                    }
                    if (FAILED(created)) {
                        library.Reset();
                        library_storage.clear();
                        cache_status = PipelineCacheStatus::Corrupt;
                    } else {
                        library_from_blob = true;
                    }
                } else {
                    cache_status = PipelineCacheStatus::Corrupt;
                }
            }
            if (!library) {
                ComPtr<ID3D12Device1> device1;
                if (SUCCEEDED(device.QueryInterface(IID_PPV_ARGS(device1.GetAddressOf())))) {
                    (void)device1->CreatePipelineLibrary(nullptr, 0,
                                                         IID_PPV_ARGS(library.GetAddressOf()));
                }
            }
        }
        const bool had_rejected_blob = cache_status == PipelineCacheStatus::Corrupt ||
                                       cache_status == PipelineCacheStatus::VersionMismatch ||
                                       cache_status == PipelineCacheStatus::KeyMismatch;
        if (library_from_blob && SUCCEEDED(library->LoadGraphicsPipeline(
                                    kBlitPsoName, &desc, IID_PPV_ARGS(pipeline.GetAddressOf())))) {
            loaded_from_library = true;
            ++cache_hits;
        }
        if (!pipeline) {
            if (library_from_blob) {
                library.Reset();
                library_storage.clear();
                ComPtr<ID3D12Device1> device1;
                if (SUCCEEDED(device.QueryInterface(IID_PPV_ARGS(device1.GetAddressOf())))) {
                    (void)device1->CreatePipelineLibrary(nullptr, 0, IID_PPV_ARGS(library.GetAddressOf()));
                }
                cache_status = PipelineCacheStatus::Corrupt;
            }
            check(device.CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(pipeline.GetAddressOf())),
                  "Create blit pipeline state");
            if (had_rejected_blob || library_from_blob) {
                ++cache_rebuilds;
            } else {
                ++cache_misses;
            }
            if (library) {
                (void)library->StorePipeline(kBlitPsoName, pipeline.Get());
            }
            store_cache();
        }
    }

public:
    // Export after creation: the freshly stored pipeline is serialized through the envelope so the
    // next process can load it, and an in-memory seed is persisted when a path is configured.
    void store_cache() {
        if (!library || cache_path.empty() || cache_stored || (loaded_from_disk && loaded_from_library)) {
            return;
        }
        const SIZE_T bytes = library->GetSerializedSize();
        if (bytes == 0) {
            return;
        }
        std::vector<std::byte> blob(bytes);
        if (FAILED(library->Serialize(blob.data(), blob.size()))) {
            return;
        }
        cache_blob_bytes = blob.size();
        cache_stored = store_pipeline_cache_file(cache_path, cache_key, blob);
    }

    [[nodiscard]] std::vector<std::byte> export_cache() const {
        if (!library) {
            return {};
        }
        const SIZE_T bytes = library->GetSerializedSize();
        if (bytes == 0) {
            return {};
        }
        std::vector<std::byte> out(bytes);
        check(library->Serialize(out.data(), out.size()), "Serialize ID3D12PipelineLibrary");
        // Exports carry the same versioned envelope the on-disk path uses, so a blob handed to
        // another Device is validated against this pipeline's key before it can be loaded.
        return encode_pipeline_cache(cache_key, out);
    }

    [[nodiscard]] PipelineCacheStats cache_stats() const {
        PipelineCacheStats stats;
        stats.status = cache_status;
        stats.key = cache_key.hash;
        stats.hits = cache_hits;
        stats.misses = cache_misses;
        stats.rebuilds = cache_rebuilds;
        stats.blob_bytes = cache_blob_bytes;
        stats.stored = cache_stored;
        stats.path = cache_path.string();
        return stats;
    }
};

} // namespace

struct Device::State {
    static constexpr std::size_t kCopySlots = 4;

    struct CopySlot {
        ComPtr<ID3D12CommandAllocator> allocator;
        ComPtr<ID3D12GraphicsCommandList> commands;
        UINT64 fence_value = 0;
        ComPtr<ID3D12Resource> fallback_staging;
        std::vector<ComPtr<ID3D12Resource>> targets;
    };

    struct BackingHeap {
        ComPtr<ID3D12Heap> heap;
        HeapKind kind = HeapKind::Buffers;
        UINT64 capacity = 0;
        bool resident = true;
    };

    struct DeferredBlockFree {
        SuballocationBlock block{};
        UINT64 direct_fence = 0;
        UINT64 copy_fence = 0;
        ComPtr<ID3D12Resource> resource;
    };

    DeviceOptions device_options;
    AdapterInfo adapter_info;
    ComPtr<IDXGIAdapter1> dxgi_adapter;
    ComPtr<ID3D12Device> device;
    // True when the device and at least the DIRECT queue came from `ExternalDeviceContract`.
    bool external_device = false;
    bool owns_copy_queue = true;
    D3D12_RESOURCE_HEAP_TIER heap_tier = D3D12_RESOURCE_HEAP_TIER_1;

    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commands;
    ComPtr<ID3D12RootSignature> bind_root;
    ComPtr<ID3D12Fence> fence;
    FenceEvent event;
    mutable std::mutex queue_mutex;
    // Atomic so the destruction path can snapshot "everything submitted so far" for a chunk
    // quiescence proof without racing a submitting thread.
    std::atomic<UINT64> sequence{0};
    HRESULT queue_error = S_OK;

    ComPtr<ID3D12CommandQueue> copy_queue;
    ComPtr<ID3D12Fence> copy_queue_fence;
    FenceEvent copy_event;
    // The destruction path runs outside queue_mutex. It must never share the auto-reset event that a
    // submitting thread is blocked on, otherwise one signal wakes only one of the two waiters and
    // the other waits forever.
    FenceEvent retire_event;
    FenceEvent retire_copy_event;
    mutable std::mutex copy_mutex;
    std::atomic<UINT64> copy_sequence{0};
    std::atomic<HRESULT> copy_error{S_OK};
    std::array<CopySlot, kCopySlots> copy_slots;
    std::size_t copy_slot_cursor = 0;
    ComPtr<ID3D12Resource> staging_ring_resource;
    std::byte* staging_ring_mapped = nullptr;
    std::unique_ptr<BoundedStagingRing> staging_ring;

    std::atomic<std::uint64_t> staging_fallback_allocations{0};
    std::atomic<std::uint64_t> copy_queue_submissions{0};

    // External command-list submissions. Tokens keep each referenced Buffer::Resource (and its
    // heap allocation) alive until the DIRECT fence covering the submission completes.
    struct ExternalInflight {
        SubmissionReceipt receipt;
        std::vector<std::shared_ptr<const void>> tokens;
    };
    std::deque<SubmissionReceipt> external_receipts;
    std::deque<ExternalInflight> external_inflight;
    std::uint64_t next_submission_id = 1;
    std::uint64_t next_command_list_id = 1;
    std::atomic<std::uint64_t> external_submissions{0};
    std::atomic<std::uint64_t> uploaded_bytes{0};
    struct PerformanceBaseline {
        bool valid = false;
        std::uint64_t frame_index = 0;
        std::uint64_t copy_submissions = 0;
        std::uint64_t uploaded_bytes = 0;
        std::uint64_t streamed_bytes = 0;
        std::uint64_t evictions = 0;
        std::uint64_t promotions = 0;
        std::chrono::steady_clock::time_point time{};
    };
    mutable PerformanceBaseline perf_baseline{};
    mutable std::mutex perf_mutex;
    std::atomic<std::uint64_t> direct_queue_wait_on_copy_count{0};
    std::atomic<std::uint64_t> copy_queue_wait_on_direct_count{0};
    std::atomic<std::uint64_t> last_direct_wait_value{0};
    std::atomic<std::uint64_t> last_copy_wait_value{0};
    std::atomic<std::uint64_t> direct_committed_allocations{0};
    std::atomic<std::uint64_t> eviction_count{0};
    std::atomic<std::uint64_t> promotion_count{0};
    std::atomic<std::size_t> streaming_texture_count{0};
    std::atomic<std::size_t> streaming_evicted_count{0};
    std::atomic<std::uint64_t> mip_reclaimed_bytes{0};
    std::atomic<std::uint64_t> mip_promotion_count{0};
    std::atomic<std::uint64_t> mip_clamped_blit_count{0};
    std::atomic<std::uint64_t> streamed_mip_count{0};
    std::atomic<std::uint64_t> streamed_bytes{0};
    // Live mip-streaming textures, for budget-driven mip eviction. Device is externally serialized,
    // so the pointers are stable for the duration of a trim call.
    std::vector<Device::Texture2D::Resource*> streaming_resources;

    void register_streaming_texture(Device::Texture2D::Resource* resource) {
        const std::lock_guard lock(vram_mutex);
        streaming_resources.push_back(resource);
    }

    void unregister_streaming_texture(Device::Texture2D::Resource* resource) {
        const std::lock_guard lock(vram_mutex);
        streaming_resources.erase(
            std::remove(streaming_resources.begin(), streaming_resources.end(), resource),
            streaming_resources.end());
    }

    mutable std::mutex vram_mutex;
    HeapSuballocator suballocator;
    std::vector<BackingHeap> backing_heaps;
    std::vector<DeferredBlockFree> deferred_block_frees;
    ResidencyController residency;
    std::unordered_map<std::uint64_t, ComPtr<ID3D12Pageable>> standalone_pageables;
    std::uint64_t next_vram_id = 1;
    std::atomic<std::uint64_t> frame_index{1};
    std::atomic<std::uint64_t> budget_override{0};

    std::vector<std::byte> pipeline_cache_seed;
    bool blit_loaded_from_cache = false;
    ComPtr<ID3D12DescriptorHeap> clear_dsv_heap;
    std::unique_ptr<BlitPipeline> blits;
    std::unique_ptr<BlitTimestamps> blit_timestamps;
    // Descriptor memory this backend owns and recycles. Texture SRVs are versioned per texture, so
    // an unchanged binding is not rewritten and a changed resource is rebound before the draw.
    std::unique_ptr<detail::DescriptorPool> descriptor_pool;
    std::atomic<std::uint64_t> descriptor_updates{0};
    std::atomic<std::uint64_t> descriptor_reuses{0};
    std::atomic<std::uint64_t> descriptor_releases{0};
    static constexpr std::uint32_t kInvalidDescriptor = 0xFFFFFFFFU;

    [[nodiscard]] detail::DescriptorPool::Lease acquire_source_descriptor();
    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE source_srv(Device::Texture2D::Resource& texture,
                                                         ID3D12Resource* resource, UINT mip,
                                                         DXGI_FORMAT format);
    void release_texture_srv(Device::Texture2D::Resource& texture);
    // Keep both resources alive until completion, including on a failed wait.
    ComPtr<ID3D12Resource> pending_resource;
    ComPtr<ID3D12Resource> pending_copy_peer;
    UINT64 direct_transfer_fence = 0;

    explicit State(Adapter kind, const DeviceOptions& init_options = {},
                   std::span<const std::byte> initial_pipeline_cache = {})
        : device_options(init_options),
          dxgi_adapter(select_adapter(kind)),
          suballocator(init_options.heap_chunk_bytes),
          budget_override(init_options.budget_override_bytes) {
        DXGI_ADAPTER_DESC1 desc{};
        check(dxgi_adapter->GetDesc1(&desc), "GetDesc1");
        check(D3D12CreateDevice(dxgi_adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(device.GetAddressOf())),
              "D3D12CreateDevice");
        capture_capabilities(desc);
        create_owned_queues();
        initialize_after_queues(initial_pipeline_cache);
    }

    // Adopts a runtime-owned device. This State takes exactly one COM reference to each borrowed
    // object and releases only that reference, so cleanup never destroys the runtime's device or
    // queues.
    State(Adapter expected_adapter, const ExternalDeviceContract& contract,
          const DeviceOptions& init_options = {},
          std::span<const std::byte> initial_pipeline_cache = {})
        : device_options(init_options),
          suballocator(init_options.heap_chunk_bytes),
          budget_override(init_options.budget_override_bytes) {
        if (contract.device == nullptr) {
            throw std::invalid_argument("Adopted D3D12 device is null");
        }
        if (contract.direct_queue == nullptr) {
            throw std::invalid_argument("Adopted D3D12 device needs a DIRECT queue");
        }
        device = contract.device;
        queue = contract.direct_queue;
        external_device = true;
        check(device->GetDeviceRemovedReason(), "Adopted D3D12 device is removed");
        const LUID luid = device->GetAdapterLuid();
        dxgi_adapter = dxgi_adapter_for_luid(luid);
        DXGI_ADAPTER_DESC1 desc{};
        check(dxgi_adapter->GetDesc1(&desc), "GetDesc1 on adopted adapter");
        const bool software = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0 || desc.VendorId == 0x1414U;
        if (expected_adapter == Adapter::Hardware && contract.require_hardware && software) {
            throw std::invalid_argument(
                "Adopted D3D12 device is a software adapter but hardware was required; no WARP fallback");
        }
        if (expected_adapter == Adapter::Warp && !software) {
            throw std::invalid_argument("Adopted D3D12 device is not the requested WARP adapter");
        }
        capture_capabilities(desc);
        if (contract.copy_queue != nullptr) {
            copy_queue = contract.copy_queue;
            owns_copy_queue = false;
        } else {
            D3D12_COMMAND_QUEUE_DESC copy_desc{};
            copy_desc.Type = D3D12_COMMAND_LIST_TYPE_COPY;
            check(device->CreateCommandQueue(&copy_desc, IID_PPV_ARGS(copy_queue.GetAddressOf())),
                  "CreateCopyCommandQueue on adopted device");
        }
        validate_external_queues();
        initialize_after_queues(initial_pipeline_cache);
    }

    void capture_capabilities(const DXGI_ADAPTER_DESC1& desc) {
        const auto luid = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(desc.AdapterLuid.HighPart)) << 32) |
                          desc.AdapterLuid.LowPart;
        D3D12_FEATURE_DATA_ARCHITECTURE1 arch{};
        bool is_uma = false;
        bool is_cache_coherent_uma = false;
        if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE1, &arch, sizeof(arch)))) {
            is_uma = arch.UMA != FALSE;
            is_cache_coherent_uma = arch.CacheCoherentUMA != FALSE;
        }
        D3D12_FEATURE_DATA_D3D12_OPTIONS options0{};
        if (SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options0, sizeof(options0)))) {
            heap_tier = options0.ResourceHeapTier;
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
    }

    void create_owned_queues() {
        D3D12_COMMAND_QUEUE_DESC queue_desc{};
        queue_desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        check(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(queue.GetAddressOf())), "CreateCommandQueue");
        D3D12_COMMAND_QUEUE_DESC copy_desc{};
        copy_desc.Type = D3D12_COMMAND_LIST_TYPE_COPY;
        check(device->CreateCommandQueue(&copy_desc, IID_PPV_ARGS(copy_queue.GetAddressOf())),
              "CreateCopyCommandQueue");
    }

    // Fences and command objects are always owned by this backend, even when the device and queues
    // are borrowed. They are created on the adopted device and signalled on the adopted queue.
    void initialize_after_queues(std::span<const std::byte> initial_pipeline_cache) {
        check(device->CreateCommandAllocator(
                  D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(allocator.GetAddressOf())),
              "CreateCommandAllocator");
        check(device->CreateCommandList(
                  0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr,
                  IID_PPV_ARGS(commands.GetAddressOf())),
              "CreateCommandList");
        check(commands->Close(), "Close initial command list");
        check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence.GetAddressOf())), "CreateFence");
        check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(copy_queue_fence.GetAddressOf())),
              "CreateCopyFence");
        for (auto& slot : copy_slots) {
            check(device->CreateCommandAllocator(
                      D3D12_COMMAND_LIST_TYPE_COPY, IID_PPV_ARGS(slot.allocator.GetAddressOf())),
                  "CreateCopyCommandAllocator");
            check(device->CreateCommandList(
                      0, D3D12_COMMAND_LIST_TYPE_COPY, slot.allocator.Get(), nullptr,
                      IID_PPV_ARGS(slot.commands.GetAddressOf())),
                  "CreateCopyCommandList");
            check(slot.commands->Close(), "Close initial copy command list");
        }
        staging_ring = std::make_unique<BoundedStagingRing>(device_options.staging_ring_bytes);
        staging_ring_resource = allocate_buffer(
            device_options.staging_ring_bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
        const D3D12_RANGE no_reads{0, 0};
        void* mapped = nullptr;
        check(staging_ring_resource->Map(0, &no_reads, &mapped), "Map persistent upload staging ring");
        staging_ring_mapped = static_cast<std::byte*>(mapped);

        pipeline_cache_seed.assign(initial_pipeline_cache.begin(), initial_pipeline_cache.end());
        if (device_options.enable_pipeline_cache && device_options.pipeline_cache_path.empty()) {
            device_options.pipeline_cache_path = default_pipeline_cache_path("blit").string();
        }
        descriptor_pool = std::make_unique<detail::DescriptorPool>(*device.Get(), 256U, 16U);
    }

    // The only trustworthy identity check for a queue is the device COM pointer it reports. Queue
    // type is checked separately because a COPY queue cannot execute graphics work.
    static ComPtr<ID3D12Device> queue_owner(ID3D12CommandQueue& candidate) {
        ComPtr<ID3D12DeviceChild> child;
        check(candidate.QueryInterface(IID_PPV_ARGS(child.GetAddressOf())), "QueryInterface queue device");
        ComPtr<ID3D12Device> owner;
        check(child->GetDevice(IID_PPV_ARGS(owner.GetAddressOf())), "GetDevice from queue");
        return owner;
    }

    void validate_external_queues() {
        if (queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) {
            throw std::invalid_argument("Adopted direct_queue is not a DIRECT command queue");
        }
        if (copy_queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_COPY) {
            throw std::invalid_argument("Adopted copy_queue is not a COPY command queue");
        }
        if (queue_owner(*queue.Get()).Get() != device.Get()) {
            throw std::invalid_argument("Adopted direct_queue belongs to a different D3D12 device");
        }
        if (queue_owner(*copy_queue.Get()).Get() != device.Get()) {
            throw std::invalid_argument("Adopted copy_queue belongs to a different D3D12 device");
        }

        // A real submission on each borrowed queue proves it accepts this device's command lists.
        // An empty list plus a fence signal cannot change rendering state and leaves the queue empty.
        ComPtr<ID3D12Fence> probe;
        check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(probe.GetAddressOf())),
              "CreateFence for adopted queue probe");
        HANDLE probe_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (probe_event == nullptr) {
            throw std::runtime_error("CreateEvent for adopted queue probe failed");
        }
        struct EventGuard {
            HANDLE handle;
            ~EventGuard() { if (handle != nullptr) CloseHandle(handle); }
        } guard{probe_event};

        UINT64 value = 0;
        for (ID3D12CommandQueue* candidate : {queue.Get(), copy_queue.Get()}) {
            ComPtr<ID3D12CommandAllocator> probe_allocator;
            check(device->CreateCommandAllocator(
                      candidate->GetDesc().Type, IID_PPV_ARGS(probe_allocator.GetAddressOf())),
                  "CreateCommandAllocator for adopted queue probe");
            ComPtr<ID3D12GraphicsCommandList> probe_list;
            check(device->CreateCommandList(0, candidate->GetDesc().Type, probe_allocator.Get(), nullptr,
                                            IID_PPV_ARGS(probe_list.GetAddressOf())),
                  "CreateCommandList for adopted queue probe");
            check(probe_list->Close(), "Close adopted queue probe list");
            ID3D12CommandList* lists[] = {probe_list.Get()};
            candidate->ExecuteCommandLists(1, lists);
            ++value;
            check(candidate->Signal(probe.Get(), value), "Signal adopted queue probe fence");
            if (probe->GetCompletedValue() < value) {
                check(probe->SetEventOnCompletion(value, probe_event),
                      "SetEventOnCompletion for adopted queue probe");
                if (WaitForSingleObject(probe_event, 5000) != WAIT_OBJECT_0) {
                    throw std::runtime_error("Adopted D3D12 queue did not complete the probe submission");
                }
            }
            check(device->GetDeviceRemovedReason(), "Adopted queue probe device status");
        }
    }

    ~State() {
        if (!FAILED(device->GetDeviceRemovedReason())) {
            if (copy_sequence > 0 && copy_queue_fence && copy_queue_fence->GetCompletedValue() < copy_sequence) {
                if (FAILED(copy_error)) {
                    if (FAILED(copy_queue->Signal(copy_queue_fence.Get(), copy_sequence)) &&
                        SUCCEEDED(device->GetDeviceRemovedReason())) {
                        ComPtr<ID3D12Device5> removable;
                        if (SUCCEEDED(device.As(&removable))) {
                            removable->RemoveDevice();
                        } else {
                            std::terminate(); // No fence or device removal can prove the resources safe to release.
                        }
                    }
                }
                if (FAILED(copy_queue_fence->SetEventOnCompletion(copy_sequence, nullptr)) &&
                    copy_queue_fence->GetCompletedValue() < copy_sequence &&
                    SUCCEEDED(device->GetDeviceRemovedReason())) {
                    std::terminate();
                }
            }
            if (sequence > 0 && fence && fence->GetCompletedValue() < sequence) {
                if (FAILED(queue_error)) {
                    (void)queue->Signal(fence.Get(), sequence);
                }
                (void)fence->SetEventOnCompletion(sequence, nullptr);
            }
        }
        deferred_block_frees.clear();
        if (staging_ring_resource && staging_ring_mapped) {
            const D3D12_RANGE no_writes{0, 0};
            staging_ring_resource->Unmap(0, &no_writes);
            staging_ring_mapped = nullptr;
        }
    }

    bool should_spill_sampled_to_l0(std::uint64_t request_bytes) const {
        if (!dxgi_adapter) {
            return false;
        }
        static thread_local std::chrono::steady_clock::time_point last_sample{};
        static thread_local DXGI_QUERY_VIDEO_MEMORY_INFO cached_local{};
        static thread_local DXGI_QUERY_VIDEO_MEMORY_INFO cached_non_local{};
        static thread_local bool have_sample = false;
        const auto now = std::chrono::steady_clock::now();
        if (!have_sample || (now - last_sample) >= std::chrono::milliseconds(50)) {
            ComPtr<IDXGIAdapter3> adapter3;
            if (FAILED(dxgi_adapter.As(&adapter3))) {
                return false;
            }
            if (FAILED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &cached_local)) ||
                FAILED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &cached_non_local))) {
                return false;
            }
            last_sample = now;
            have_sample = true;
        }
        if (cached_local.Budget == 0ULL || cached_non_local.Budget == 0ULL) {
            return false;
        }
        constexpr std::uint64_t kMiB = 1024ULL * 1024ULL;
        const std::uint64_t l1_headroom = (cached_local.Budget <= 4608ULL * kMiB)
                                              ? (cached_local.Budget * 45ULL / 100ULL)
                                              : (cached_local.Budget * 22ULL / 100ULL);
        const std::uint64_t l0_headroom = cached_non_local.Budget * 10ULL / 100ULL;
        const std::uint64_t l1_soft = cached_local.Budget > l1_headroom ? (cached_local.Budget - l1_headroom) : 0ULL;
        const std::uint64_t l0_soft = cached_non_local.Budget > l0_headroom ? (cached_non_local.Budget - l0_headroom) : 0ULL;
        return (cached_local.CurrentUsage + request_bytes > l1_soft) &&
               (cached_non_local.CurrentUsage + request_bytes <= l0_soft);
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

    std::uint64_t pending_deferred_free_bytes_locked() const noexcept {
        std::uint64_t total = 0ULL;
        for (const auto& item : deferred_block_frees) {
            if (item.block.is_valid()) {
                total += item.block.size;
            }
        }
        return total;
    }

    void reclaim_deferred_blocks_locked() {
        const auto dc = fence ? fence->GetCompletedValue() : 0ULL;
        const auto cc = copy_queue_fence ? copy_queue_fence->GetCompletedValue() : 0ULL;
        deferred_block_frees.erase(
            std::remove_if(deferred_block_frees.begin(), deferred_block_frees.end(),
                           [&](DeferredBlockFree& item) {
                               if (item.direct_fence <= dc && item.copy_fence <= cc) {
                                   // Release the backing D3D12 resource before returning its heap
                                   // block to the suballocator so placed memory cannot alias early.
                                   item.resource.Reset();
                                   if (item.block.is_valid()) {
                                       const auto freed = suballocator.free(item.block);
                                       if (freed.chunk_became_empty) {
                                           suballocator.set_chunk_quiescence(
                                               freed.heap_index, sequence.load(), copy_sequence.load());
                                       }
                                   }
                                   return true;
                               }
                               return false;
                           }),
            deferred_block_frees.end());
    }

    // Returns empty chunks whose quiescence proof both queues have completed past. The proof is the
    // last submitted sequence of each queue at the moment the chunk emptied, so it covers every
    // submission that could reference the chunk rather than only the last resource placed in it.
    std::size_t reclaim_empty_chunks_locked() {
        if (!fence || !copy_queue_fence) {
            return 0U;
        }
        const auto reclaimable = suballocator.reclaimable_chunks(
            fence->GetCompletedValue(), copy_queue_fence->GetCompletedValue());
        std::size_t released = 0U;
        for (const auto heap_index : reclaimable) {
            const auto bytes = suballocator.retire_chunk(heap_index);
            if (bytes == 0ULL) {
                continue;
            }
            if (heap_index < backing_heaps.size()) {
                backing_heaps[heap_index].heap.Reset();
                backing_heaps[heap_index].capacity = 0ULL;
                backing_heaps[heap_index].resident = false;
            }
            residency.mark_heap_resident(heap_index, false);
            ++released;
        }
        return released;
    }

    // Destructor path: the submitting queue may still reference this resource, and an evicted
    // resource has to be resident again before the last reference is released.
    // Bounded wait that also gives up when the device is removed, so a destructor can never block
    // forever on a fence that will never be signalled.
    bool wait_for_retirement(ID3D12Fence& retire_fence, UINT64 value, HANDLE event_handle) noexcept {
        if (FAILED(retire_fence.SetEventOnCompletion(value, event_handle))) {
            return false;
        }
        for (;;) {
            const auto status = WaitForSingleObject(event_handle, 1000);
            if (status == WAIT_OBJECT_0) {
                return true;
            }
            if (status != WAIT_TIMEOUT || retire_fence.GetCompletedValue() >= value) {
                return status == WAIT_TIMEOUT;
            }
            if (FAILED(device->GetDeviceRemovedReason())) {
                return false;
            }
        }
    }

    void retire_resource(std::uint64_t vram_id, UINT64 direct_fence, UINT64 copy_fence) noexcept {
        if (!device || FAILED(device->GetDeviceRemovedReason())) {
            return;
        }
        if (copy_fence != 0ULL && copy_queue_fence && copy_queue_fence->GetCompletedValue() < copy_fence &&
            SUCCEEDED(copy_error) && retire_copy_event.handle) {
            (void)wait_for_retirement(*copy_queue_fence.Get(), copy_fence, retire_copy_event.handle);
        }
        if (direct_fence != 0ULL && fence && fence->GetCompletedValue() < direct_fence &&
            SUCCEEDED(queue_error) && retire_event.handle) {
            (void)wait_for_retirement(*fence.Get(), direct_fence, retire_event.handle);
        }
        if (vram_id == 0ULL) {
            return;
        }
        const std::lock_guard vlock(vram_mutex);
        const auto entry = residency.get(vram_id);
        if (!entry.has_value() || entry->resident) {
            return;
        }
        if (entry->heap_index != std::numeric_limits<std::uint32_t>::max()) {
            if (entry->heap_index < backing_heaps.size() && backing_heaps[entry->heap_index].heap) {
                ID3D12Pageable* pageables[] = {backing_heaps[entry->heap_index].heap.Get()};
                if (SUCCEEDED(device->MakeResident(1, pageables))) {
                    backing_heaps[entry->heap_index].resident = true;
                    suballocator.set_chunk_resident(entry->heap_index, true);
                    residency.mark_heap_resident(entry->heap_index, true);
                }
            }
            return;
        }
        const auto it = standalone_pageables.find(vram_id);
        if (it != standalone_pageables.end()) {
            ID3D12Pageable* pageables[] = {it->second.Get()};
            if (SUCCEEDED(device->MakeResident(1, pageables))) {
                residency.mark_resident(vram_id, true);
            }
        }
    }

    // Placed resources created with ALLOW_RENDER_TARGET/ALLOW_DEPTH_STENCIL must be initialized
    // (Discard, Clear, or Copy) before first use: committed resources are zero-initialized by the
    // runtime, but a placed resource may recycle heap memory from a retired resource.
    void initialize_placed_texture(const ComPtr<ID3D12Resource>& resource, bool depth_stencil) {
        const std::lock_guard lock(queue_mutex);
        const auto complete = next_completion();
        if (direct_transfer_fence != 0) {
            wait_for(direct_transfer_fence);
        }
        const auto writable =
            depth_stencil ? D3D12_RESOURCE_STATE_DEPTH_WRITE : D3D12_RESOURCE_STATE_RENDER_TARGET;
        check(allocator->Reset(), "Reset placed-resource initialization allocator");
        check(commands->Reset(allocator.Get(), nullptr), "Reset placed-resource initialization list");
        auto to_writable = transition(resource.Get(), D3D12_RESOURCE_STATE_COMMON, writable);
        commands->ResourceBarrier(1, &to_writable);
        commands->DiscardResource(resource.Get(), nullptr);
        auto to_common = transition(resource.Get(), writable, D3D12_RESOURCE_STATE_COMMON);
        commands->ResourceBarrier(1, &to_common);
        check(commands->Close(), "Close placed-resource initialization list");
        execute(commands.Get());
        signal(complete);
        wait_for(complete);
    }

    ComPtr<ID3D12Resource> allocate_managed(
        const D3D12_RESOURCE_DESC& desc, HeapKind kind, D3D12_RESOURCE_STATES initial_state,
        const D3D12_CLEAR_VALUE* clear_value, std::uint32_t mip_levels,
        SuballocationBlock& out_block, std::uint64_t& out_vram_id, std::uint64_t& out_byte_size,
        bool prefer_small_alignment = false) {
        auto placed_desc = desc;
        const auto standard = device->GetResourceAllocationInfo(0, 1, &desc);
        auto alloc_info = standard;
        if (prefer_small_alignment && device_options.enable_heap_suballocation) {
            auto small_desc = desc;
            small_desc.Alignment = D3D12_SMALL_RESOURCE_PLACEMENT_ALIGNMENT;
            const auto small_info = device->GetResourceAllocationInfo(0, 1, &small_desc);
            if (small_info.Alignment == small_desc.Alignment && small_info.SizeInBytes != 0ULL &&
                small_info.SizeInBytes < alloc_info.SizeInBytes) {
                placed_desc = small_desc;
                alloc_info = small_info;
            }
        }
        out_byte_size = alloc_info.SizeInBytes;
        const std::uint64_t alignment = placed_desc.Alignment != desc.Alignment
            ? alloc_info.Alignment
            : std::max<std::uint64_t>(alloc_info.Alignment, D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT);
        const std::lock_guard vlock(vram_mutex);
        out_vram_id = next_vram_id++;
        reclaim_deferred_blocks_locked();
        (void)reclaim_empty_chunks_locked();

        if (device_options.enable_heap_suballocation) {
            auto block = suballocator.try_allocate(kind, alloc_info.SizeInBytes, alignment);
            if (!block.has_value()) {
                // Size-class ladder: a small allocation reserves a small chunk instead of a whole
                // default chunk, while a request larger than the largest class gets a dedicated
                // chunk rounded to the placement alignment. SizeInBytes must stay a multiple of
                // that alignment, which suggest_chunk_bytes guarantees.
                constexpr std::uint64_t placement_alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT;
                const std::uint64_t chunk_size =
                    suballocator.suggest_chunk_bytes(alloc_info.SizeInBytes, alignment);
                if (chunk_size == 0ULL) {
                    throw std::overflow_error("VRAM heap chunk size overflows the 64-bit heap range");
                }
                D3D12_HEAP_DESC hd{};
                hd.SizeInBytes = chunk_size;
                hd.Properties.Type = D3D12_HEAP_TYPE_DEFAULT;
                hd.Properties.CreationNodeMask = 1;
                hd.Properties.VisibleNodeMask = 1;
                hd.Alignment = placement_alignment;
                hd.Flags = heap_flags_for(kind, heap_tier);
                ComPtr<ID3D12Heap> heap;
                if (kind == HeapKind::NonRtDsTextures && should_spill_sampled_to_l0(chunk_size)) {
                    D3D12_HEAP_DESC l0_hd = hd;
                    l0_hd.Properties.Type = D3D12_HEAP_TYPE_CUSTOM;
                    l0_hd.Properties.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
                    l0_hd.Properties.MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
                    (void)device->CreateHeap(&l0_hd, IID_PPV_ARGS(heap.GetAddressOf()));
                }
                if (!heap) {
                    check(device->CreateHeap(&hd, IID_PPV_ARGS(heap.GetAddressOf())), "CreateHeap for VRAM suballocation");
                }
                (void)suballocator.add_chunk(kind, chunk_size);
                backing_heaps.push_back(BackingHeap{std::move(heap), kind, chunk_size, true});
                block = suballocator.try_allocate(kind, alloc_info.SizeInBytes, alignment);
            }
            if (block.has_value()) {
                out_block = *block;
                ComPtr<ID3D12Resource> resource;
                const auto placed = device->CreatePlacedResource(
                    backing_heaps[block->heap_index].heap.Get(), block->offset, &placed_desc,
                    initial_state, clear_value, IID_PPV_ARGS(resource.GetAddressOf()));
                if (FAILED(placed)) {
                    // Partial allocation: return the range before reporting the failure, so a failed
                    // placement cannot permanently consume heap space or leak the chunk. A chunk
                    // that empties here has never been referenced by GPU work, and the snapshot
                    // still covers everything submitted so far.
                    const auto freed = suballocator.free(*block);
                    if (freed.chunk_became_empty) {
                        suballocator.set_chunk_quiescence(
                            freed.heap_index, sequence.load(), copy_sequence.load());
                    }
                    out_block = {};
                    check(placed, "CreatePlacedResource");
                }
                residency.register_resource(ResidencyEntry{
                    out_vram_id, block->heap_index, kind, alloc_info.SizeInBytes,
                    frame_index.load(), mip_levels, 0U, (kind == HeapKind::RtDsTextures), true});
                return resource;
            }
        }

        out_block = {};
        out_byte_size = standard.SizeInBytes;
        ComPtr<ID3D12Resource> resource;
        if (kind == HeapKind::NonRtDsTextures && should_spill_sampled_to_l0(out_byte_size)) {
            D3D12_HEAP_PROPERTIES l0_heap{};
            l0_heap.Type = D3D12_HEAP_TYPE_CUSTOM;
            l0_heap.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_NOT_AVAILABLE;
            l0_heap.MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
            l0_heap.CreationNodeMask = 1;
            l0_heap.VisibleNodeMask = 1;
            (void)device->CreateCommittedResource(
                &l0_heap, D3D12_HEAP_FLAG_NONE, &desc, initial_state, clear_value,
                IID_PPV_ARGS(resource.GetAddressOf()));
        }
        if (!resource) {
            resource = allocate(desc, D3D12_HEAP_TYPE_DEFAULT, initial_state, clear_value);
        }
        ++direct_committed_allocations;
        standalone_pageables[out_vram_id] = resource;
        residency.register_resource(ResidencyEntry{
            out_vram_id, std::numeric_limits<std::uint32_t>::max(), kind, out_byte_size,
            frame_index.load(), mip_levels, 0U, (kind == HeapKind::RtDsTextures), true});
        return resource;
    }

    void release_vram_allocation(std::uint64_t vram_id, SuballocationBlock block,
                                 UINT64 direct_dep_fence, UINT64 copy_dep_fence,
                                 ComPtr<ID3D12Resource> retired_resource = {}) {
        if (vram_id == 0ULL) {
            return;
        }
        const std::lock_guard vlock(vram_mutex);
        if (FAILED(copy_error)) {
            copy_dep_fence = std::max(copy_dep_fence, copy_sequence.load());
        }
        residency.unregister_resource(vram_id);
        standalone_pageables.erase(vram_id);
        const auto dc = fence ? fence->GetCompletedValue() : 0ULL;
        const auto cc = copy_queue_fence ? copy_queue_fence->GetCompletedValue() : 0ULL;
        if (direct_dep_fence <= dc && copy_dep_fence <= cc) {
            retired_resource.Reset();
            if (block.is_valid()) {
                const auto freed = suballocator.free(block);
                if (freed.chunk_became_empty) {
                    suballocator.set_chunk_quiescence(
                        freed.heap_index, sequence.load(), copy_sequence.load());
                }
            }
        } else if (block.is_valid() || retired_resource) {
            deferred_block_frees.push_back(DeferredBlockFree{
                block, direct_dep_fence, copy_dep_fence, std::move(retired_resource)});
        }
        // Bound the deferred-free list: anything already complete goes back immediately.
        reclaim_deferred_blocks_locked();
    }

    void ensure_resident(std::uint64_t vram_id, const SuballocationBlock& block) {
        if (vram_id == 0ULL) {
            return;
        }
        const std::lock_guard vlock(vram_mutex);
        residency.touch(vram_id, frame_index.load());
        if (block.is_valid()) {
            auto& backing = backing_heaps[block.heap_index];
            if (!backing.resident && backing.heap) {
                ID3D12Pageable* pageables[] = {backing.heap.Get()};
                check(device->MakeResident(1, pageables), "MakeResident heap chunk");
                backing_heaps[block.heap_index].resident = true;
                suballocator.set_chunk_resident(block.heap_index, true);
                residency.mark_heap_resident(block.heap_index, true);
                ++promotion_count;
            }
        } else {
            const auto entry = residency.get(vram_id);
            if (entry.has_value() && !entry->resident) {
                const auto it = standalone_pageables.find(vram_id);
                if (it != standalone_pageables.end()) {
                    ID3D12Pageable* pageables[] = {it->second.Get()};
                    check(device->MakeResident(1, pageables), "MakeResident standalone resource");
                    residency.mark_resident(vram_id, true);
                    ++promotion_count;
                }
            }
        }
    }

    std::uint64_t total_tracked_resident_bytes_locked() const noexcept {
        std::uint64_t total = 0ULL;
        for (const auto& h : backing_heaps) {
            if (h.resident) {
                total += h.capacity;
            }
        }
        for (const auto& [vid, _] : standalone_pageables) {
            const auto entry = residency.get(vid);
            if (entry.has_value() && entry->resident) {
                total += entry->byte_size;
            }
        }
        return total;
    }

    std::size_t trim_vram_to_budget(std::uint64_t target_budget_bytes) {
        std::uint64_t effective_budget = target_budget_bytes;
        if (effective_budget == 0ULL) {
            effective_budget = budget_override.load();
        }
        DXGI_QUERY_VIDEO_MEMORY_INFO dxgi_info{};
        ComPtr<IDXGIAdapter3> adapter3;
        if (SUCCEEDED(dxgi_adapter.As(&adapter3))) {
            (void)adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &dxgi_info);
        }
        if (effective_budget == 0ULL) {
            effective_budget = dxgi_info.Budget > 0ULL ? dxgi_info.Budget : adapter_info.dedicated_video_memory;
        }

        {
            const std::lock_guard vlock(vram_mutex);
            reclaim_deferred_blocks_locked();
            const std::uint64_t pending_free = pending_deferred_free_bytes_locked();
            const std::uint64_t tracked = total_tracked_resident_bytes_locked();
            const std::uint64_t active_tracked = tracked > pending_free ? (tracked - pending_free) : 0ULL;
            const std::uint64_t active_dxgi =
                dxgi_info.CurrentUsage > pending_free ? (dxgi_info.CurrentUsage - pending_free) : 0ULL;
            const std::uint64_t current_usage = std::max(active_dxgi, active_tracked);
            const auto initial_plan = residency.plan_trim(current_usage, effective_budget, 0.85);
            for (const auto h : initial_plan.demote_mips_handles) {
                residency.set_first_resident_mip(h, 1U);
            }
            // If mip-level eviction or active budget fit already satisfies demand, avoid
            // stalling both queues for whole-heap eviction checks.
            if (initial_plan.evict_heap_indices.empty() && initial_plan.evict_resource_handles.empty()) {
                (void)reclaim_empty_chunks_locked();
                return 0U;
            }
        }

        // Whole-heap or standalone pageable `device->Evict` spans unknown per-chunk submissions, so
        // drain both queues conservatively before calling `Evict`.
        wait_idle();
        wait_copy_idle();
        if (adapter3) {
            (void)adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &dxgi_info);
            if (target_budget_bytes == 0ULL && budget_override.load() == 0ULL && dxgi_info.Budget > 0ULL) {
                effective_budget = dxgi_info.Budget;
            }
        }

        const std::lock_guard vlock(vram_mutex);
        reclaim_deferred_blocks_locked();
        const std::uint64_t current_usage =
            std::max(dxgi_info.CurrentUsage, total_tracked_resident_bytes_locked());
        const auto plan = residency.plan_trim(current_usage, effective_budget, 0.85);
        for (const auto h : plan.demote_mips_handles) {
            residency.set_first_resident_mip(h, 1U);
        }

        std::vector<ID3D12Pageable*> pageables;
        pageables.reserve(plan.evict_heap_indices.size() + plan.evict_resource_handles.size());
        for (const auto heap_idx : plan.evict_heap_indices) {
            if (heap_idx < backing_heaps.size() && backing_heaps[heap_idx].resident) {
                pageables.push_back(backing_heaps[heap_idx].heap.Get());
            }
        }
        for (const auto res_handle : plan.evict_resource_handles) {
            const auto it = standalone_pageables.find(res_handle);
            const auto entry = residency.get(res_handle);
            if (it != standalone_pageables.end() && entry.has_value() && entry->resident) {
                pageables.push_back(it->second.Get());
            }
        }
        if (pageables.empty()) {
            (void)reclaim_empty_chunks_locked();
            return 0U;
        }
        check(device->Evict(static_cast<UINT>(pageables.size()), pageables.data()), "Evict cold VRAM");
        for (const auto heap_idx : plan.evict_heap_indices) {
            if (heap_idx < backing_heaps.size() && backing_heaps[heap_idx].resident) {
                backing_heaps[heap_idx].resident = false;
                suballocator.set_chunk_resident(heap_idx, false);
                residency.mark_heap_resident(heap_idx, false);
            }
        }
        for (const auto res_handle : plan.evict_resource_handles) {
            residency.mark_resident(res_handle, false);
        }
        eviction_count += pageables.size();
        (void)reclaim_empty_chunks_locked();
        return pageables.size();
    }

    void wait_copy_for_locked(UINT64 value) {
        if (value == 0ULL) {
            return;
        }
        auto completed = copy_queue_fence->GetCompletedValue();
        if (completed < value) {
            check(copy_queue_fence->SetEventOnCompletion(value, copy_event.handle), "SetCopyEventOnCompletion");
            if (WaitForSingleObject(copy_event.handle, INFINITE) != WAIT_OBJECT_0) {
                throw std::runtime_error("Waiting for the D3D12 copy queue fence failed");
            }
            completed = copy_queue_fence->GetCompletedValue();
        }
        check(device->GetDeviceRemovedReason(), "D3D12 copy queue device status");
        if (completed < value || completed == std::numeric_limits<UINT64>::max()) {
            throw std::runtime_error("D3D12 copy queue fence did not report a valid completion");
        }
        staging_ring->retire(completed);
        for (auto& slot : copy_slots) {
            if (slot.fence_value != 0 && slot.fence_value <= completed) {
                slot.fallback_staging.Reset();
                slot.targets.clear();
                slot.fence_value = 0;
            }
        }
    }

    void wait_copy_idle() {
        const std::lock_guard lock(copy_mutex);
        check(copy_error, "D3D12 copy queue submission");
        wait_copy_for_locked(copy_sequence);
    }

    void wait_copy_fence(UINT64 value) {
        if (value == 0ULL) {
            return;
        }
        const std::lock_guard lock(copy_mutex);
        check(copy_error, "D3D12 copy queue submission");
        wait_copy_for_locked(value);
    }

    void wait_for_copy_dependencies_locked(std::span<const UINT64> copy_fences) {
        check(copy_error, "D3D12 copy queue submission");
        UINT64 max_needed = 0ULL;
        const UINT64 completed_cp = copy_queue_fence->GetCompletedValue();
        for (const UINT64 cf : copy_fences) {
            if (cf > completed_cp) {
                max_needed = std::max(max_needed, cf);
            }
        }
        if (max_needed > 0ULL) {
            check(queue->Wait(copy_queue_fence.Get(), max_needed), "Direct queue Wait on Copy fence");
            ++direct_queue_wait_on_copy_count;
            last_direct_wait_value = max_needed;
        }
    }

    template <typename WriteFn, typename RecordFn>
    UINT64 submit_async_copy(const ComPtr<ID3D12Resource>& target, UINT64 direct_dep_fence,
                             std::size_t staging_bytes, std::size_t alignment, bool synchronous,
                             WriteFn write_fn, RecordFn record_fn) {
        const std::array<ComPtr<ID3D12Resource>, 1> targets{target};
        return submit_async_copy_batch(std::span<const ComPtr<ID3D12Resource>>(targets),
                                       direct_dep_fence, staging_bytes, alignment, synchronous,
                                       write_fn, record_fn);
    }

    /// One staging slice, one command list and one fence for a whole batch of copies. Every target
    /// stays alive in the slot until the returned fence completes.
    template <typename WriteFn, typename RecordFn>
    UINT64 submit_async_copy_batch(std::span<const ComPtr<ID3D12Resource>> targets,
                                   UINT64 direct_dep_fence, std::size_t staging_bytes,
                                   std::size_t alignment, bool synchronous, WriteFn write_fn,
                                   RecordFn record_fn) {
        if (targets.empty()) {
            throw std::invalid_argument("A copy batch needs at least one target resource");
        }
        const std::lock_guard lock(copy_mutex);
        check(copy_error, "D3D12 copy queue submission");
        if (copy_sequence == std::numeric_limits<UINT64>::max() - 1) {
            throw std::overflow_error("D3D12 copy fence value exhausted");
        }
        const UINT64 complete = copy_sequence + 1;
        UINT64 completed = copy_queue_fence->GetCompletedValue();
        staging_ring->retire(completed);

        std::vector<ComPtr<ID3D12Resource>> retained(targets.begin(), targets.end());
        ComPtr<ID3D12Resource> fallback_staging;
        ID3D12Resource* staging_res = nullptr;
        std::size_t staging_offset = 0;

        auto& slot = copy_slots[copy_slot_cursor % kCopySlots];
        if (slot.fence_value > copy_queue_fence->GetCompletedValue()) {
            wait_copy_for_locked(slot.fence_value);
        }
        const auto failure = detail::take_copy_test_failure();
        try {
            if (staging_bytes <= staging_ring->capacity()) {
                std::optional<StagingAllocation> slice;
                while (true) {
                    slice = staging_ring->try_reserve(staging_bytes, alignment, complete, completed);
                    if (slice.has_value()) {
                        break;
                    }
                    const auto oldest = staging_ring->oldest_fence();
                    if (!oldest.has_value()) {
                        break;
                    }
                    wait_copy_for_locked(*oldest);
                    completed = copy_queue_fence->GetCompletedValue();
                }
                if (slice.has_value()) {
                    write_fn(staging_ring_mapped + slice->offset);
                    staging_res = staging_ring_resource.Get();
                    staging_offset = slice->offset;
                }
            }

            if (!staging_res) {
                fallback_staging = allocate_buffer(staging_bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
                ++staging_fallback_allocations;
                const D3D12_RANGE no_reads{0, 0};
                void* mapped = nullptr;
                check(fallback_staging->Map(0, &no_reads, &mapped), "Map fallback upload buffer");
                const D3D12_RANGE written{0, staging_bytes};
                try {
                    write_fn(static_cast<std::byte*>(mapped));
                } catch (...) {
                    fallback_staging->Unmap(0, &written);
                    throw;
                }
                fallback_staging->Unmap(0, &written);
                staging_res = fallback_staging.Get();
                staging_offset = 0;
            }

            check(slot.allocator->Reset(), "Reset copy command allocator");
            if (slot.commands) {
                check(slot.commands->Reset(slot.allocator.Get(), nullptr), "Reset copy command list");
            } else {
                check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COPY, slot.allocator.Get(), nullptr,
                                                IID_PPV_ARGS(slot.commands.GetAddressOf())),
                      "Recreate copy command list");
            }
            try {
                record_fn(slot.commands.Get(), staging_res, staging_offset);
            } catch (...) {
                if (FAILED(slot.commands->Close())) slot.commands.Reset();
                throw;
            }
            const HRESULT closed = slot.commands->Close();
            if (FAILED(closed)) slot.commands.Reset();
            check(closed, "Close copy command list");

            if (failure == detail::CopyTestFailure::BeforeExecute) {
                check(E_FAIL, "Injected copy submission failure");
            }
            if (direct_dep_fence > fence->GetCompletedValue()) {
                check(copy_queue->Wait(fence.Get(), direct_dep_fence), "Copy queue Wait on Direct fence");
                ++copy_queue_wait_on_direct_count;
                last_copy_wait_value = direct_dep_fence;
            }
        } catch (...) {
            staging_ring->cancel_last(complete);
            throw;
        }
        slot.targets = std::move(retained);
        slot.fallback_staging = std::move(fallback_staging);
        slot.fence_value = complete;
        ++copy_slot_cursor;
        ID3D12CommandList* cmd_lists[] = {slot.commands.Get()};
        copy_queue->ExecuteCommandLists(1, cmd_lists);
        copy_sequence = complete;
        copy_error = failure == detail::CopyTestFailure::Signal ? E_FAIL :
            copy_queue->Signal(copy_queue_fence.Get(), complete);
        check(copy_error, "Signal D3D12 copy fence");
        ++copy_queue_submissions;
        uploaded_bytes.fetch_add(staging_bytes);
        if (synchronous) {
            wait_copy_for_locked(complete);
        }
        return complete;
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
        if (direct_transfer_fence != 0 && direct_transfer_fence <= completed) {
            pending_copy_peer.Reset();
            pending_resource.Reset();
            direct_transfer_fence = 0;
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
    UINT64 submit_transfer(const ComPtr<ID3D12Resource>& resource, const ComPtr<ID3D12Resource>& peer,
                           Record record, CopyCompletion completion = CopyCompletion::Completed,
                           std::initializer_list<UINT64> copy_deps = {}, UINT64* resource_last_use = nullptr) {
        const std::lock_guard lock(queue_mutex);
        const auto complete = next_completion();

        if (direct_transfer_fence != 0) {
            wait_for(direct_transfer_fence);
        }
        wait_for_copy_dependencies_locked(std::span<const UINT64>(copy_deps.begin(), copy_deps.size()));
        check(allocator->Reset(), "Reset command allocator");
        check(commands->Reset(allocator.Get(), nullptr), "Reset command list");
        record(commands.Get());
        check(commands->Close(), "Close transfer command list");

        pending_resource = resource;
        pending_copy_peer = peer;
        direct_transfer_fence = complete;
        if (resource_last_use) {
            *resource_last_use = complete;
        }
        execute(commands.Get());
        signal(complete);
        if (completion == CopyCompletion::Completed) {
            wait_for(complete);
        }
        return complete;
    }

    template <typename Record>
    UINT64 submit_copy(const ComPtr<ID3D12Resource>& resource, const ComPtr<ID3D12Resource>& staging,
                       D3D12_RESOURCE_STATES copy_state, Record record,
                       CopyCompletion completion = CopyCompletion::Completed,
                       UINT subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                       std::initializer_list<UINT64> copy_deps = {}) {
        return submit_transfer(resource, staging, [&](ID3D12GraphicsCommandList* list) {
            auto barrier = transition(resource.Get(), D3D12_RESOURCE_STATE_COMMON, copy_state, subresource);
            list->ResourceBarrier(1, &barrier);
            record(list);
            std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
            list->ResourceBarrier(1, &barrier);
        }, completion, copy_deps);
    }

    void ensure_blits_locked() {
        if (!blits) {
            BlitPipeline::CacheConfig cache;
            cache.path = device_options.pipeline_cache_path;
            cache.initial_blob = {pipeline_cache_seed.data(), pipeline_cache_seed.size()};
            cache.adapter_vendor_id = adapter_info.vendor_id;
            cache.adapter_device_id = adapter_info.device_id;
            cache.adapter_subsystem_id = adapter_info.subsystem_id;
            cache.enabled = device_options.enable_pipeline_cache;
            blits = std::make_unique<BlitPipeline>(
                *device.Get(),
                allocate_buffer(BlitPipeline::upload_capacity, D3D12_HEAP_TYPE_UPLOAD,
                                D3D12_RESOURCE_STATE_GENERIC_READ),
                cache);
            blit_loaded_from_cache = blits->loaded_from_library;
        }
    }

    std::vector<std::byte> export_blit_pipeline_cache() {
        const std::lock_guard lock(queue_mutex);
        ensure_blits_locked();
        return blits->export_cache();
    }

    PipelineCacheStats pipeline_cache_stats() {
        const std::lock_guard lock(queue_mutex);
        if (!blits) {
            PipelineCacheStats stats;
            stats.status = device_options.enable_pipeline_cache ? PipelineCacheStatus::Empty
                                                                : PipelineCacheStatus::Disabled;
            stats.path = device_options.pipeline_cache_path;
            return stats;
        }
        return blits->cache_stats();
    }

    HRESULT blit(const ComPtr<ID3D12Resource>& source, const ComPtr<ID3D12Resource>& target,
                 D3D12_CPU_DESCRIPTOR_HANDLE srv, UINT width, UINT height, const BlitOptions& options,
                 IDXGISwapChain3* swap_chain = nullptr, UINT sync_interval = 0,
                 D3D12_RESOURCE_STATES source_before = D3D12_RESOURCE_STATE_COMMON,
                 D3D12_RESOURCE_STATES target_before = D3D12_RESOURCE_STATE_COMMON,
                 std::initializer_list<UINT64> copy_deps = {},
                 UINT64* out_fence = nullptr) {
        const std::lock_guard lock(queue_mutex);
        const auto complete = next_completion();
        ensure_blits_locked();
        wait_for(blits->descriptors.next_fence());
        wait_for_copy_dependencies_locked(std::span<const UINT64>(copy_deps.begin(), copy_deps.size()));
        const auto index = blits->descriptors.next_slot();
        const auto allocation = blits->constants.reserve(sizeof(options.color_multiplier), complete);
        if (!allocation) {
            throw std::logic_error("Blit constant ring still full after a descriptor slot retired");
        }
        try {
            blits->record(*device.Get(), index, srv, source.Get(), target.Get(), width, height, options,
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
        if (out_fence) {
            *out_fence = complete;
        }
        return present_status;
    }

    // Real root-SRV bind + submission used by the cooperative host. No draw is
    // needed to make the resource reach the native command list; the bind and
    // the submission are the evidence the trace records.
    UINT64 bind_srv(const ComPtr<ID3D12Resource>& resource, D3D12_RESOURCE_STATES before,
                    UINT64 copy_dependency, UINT64& last_use) {
        constexpr auto srv_state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        {
            const std::lock_guard lock(queue_mutex);
            ensure_bind_root_locked();
        }
        return submit_transfer(resource, {}, [&](ID3D12GraphicsCommandList* list) {
            auto barrier = transition(resource.Get(), before, srv_state, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
            if (before != srv_state) list->ResourceBarrier(1, &barrier);
            list->SetGraphicsRootSignature(bind_root.Get());
            list->SetGraphicsRootShaderResourceView(0, resource->GetGPUVirtualAddress());
            if (before != srv_state) {
                std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
                list->ResourceBarrier(1, &barrier);
            }
        }, CopyCompletion::Submitted, {copy_dependency}, &last_use);
    }

    void ensure_bind_root_locked() {
        if (bind_root) {
            return;
        }
        D3D12_ROOT_PARAMETER parameter{};
        parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        parameter.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        D3D12_ROOT_SIGNATURE_DESC desc{};
        desc.NumParameters = 1;
        desc.pParameters = &parameter;
        desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |
                     D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
                     D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;
        ComPtr<ID3DBlob> signature;
        ComPtr<ID3DBlob> error;
        check(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1,
                  signature.GetAddressOf(), error.GetAddressOf()), "Serialize cooperative bind root signature");
        check(device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(),
                  IID_PPV_ARGS(bind_root.GetAddressOf())), "Create cooperative bind root signature");
    }

    CopyFenceObservation copy_fence_observation() const {
        return {copy_sequence.load(), copy_queue_fence ? copy_queue_fence->GetCompletedValue() : 0ULL};
    }

    std::uint64_t current_fence() const {
        const std::lock_guard lock(queue_mutex);
        return sequence.load();
    }

    void prune_external_locked() {
        const UINT64 completed = fence ? fence->GetCompletedValue() : 0ULL;
        external_inflight.erase(
            std::remove_if(external_inflight.begin(), external_inflight.end(),
                           [&](const ExternalInflight& item) {
                               return item.receipt.fence_value <= completed;
                           }),
            external_inflight.end());
    }

    SubmissionReceipt last_submission_receipt() const {
        const std::lock_guard lock(queue_mutex);
        return external_receipts.empty() ? SubmissionReceipt{} : external_receipts.back();
    }

    bool submission_complete(std::uint64_t submission_id) const {
        const std::lock_guard lock(queue_mutex);
        if (!fence) {
            return false;
        }
        const auto completed = fence->GetCompletedValue();
        for (const auto& receipt : external_receipts) {
            if (receipt.submission_id == submission_id) {
                return receipt.fence_value != 0ULL && completed >= receipt.fence_value;
            }
        }
        return false;
    }

    QueueSyncStats queue_sync_stats() const {
        QueueSyncStats stats{};
        stats.direct_waits_on_copy = direct_queue_wait_on_copy_count.load();
        stats.copy_waits_on_direct = copy_queue_wait_on_direct_count.load();
        stats.last_direct_wait_value = last_direct_wait_value.load();
        stats.last_copy_wait_value = last_copy_wait_value.load();
        stats.direct_submitted = sequence.load();
        stats.copy_submitted = copy_sequence.load();
        stats.direct_completed = fence ? fence->GetCompletedValue() : 0ULL;
        stats.copy_completed = copy_queue_fence ? copy_queue_fence->GetCompletedValue() : 0ULL;
        return stats;
    }

    std::uint64_t completed_fence() const {
        check(device->GetDeviceRemovedReason(), "D3D12 queue device status");
        return fence->GetCompletedValue();
    }

    void wait_fence(std::uint64_t value) {
        const std::lock_guard lock(queue_mutex);
        check(queue_error, "D3D12 queue submission");
        wait_for(std::min(value, sequence.load()));
    }

    UINT64 submit_barriers(const std::vector<D3D12_RESOURCE_BARRIER>& barriers,
                           std::span<const UINT64> copy_deps = {}) {
        if (barriers.empty()) {
            return 0ULL;
        }
        const std::lock_guard lock(queue_mutex);
        const auto complete = next_completion();
        if (direct_transfer_fence != 0) {
            wait_for(direct_transfer_fence);
        }
        wait_for_copy_dependencies_locked(copy_deps);
        check(allocator->Reset(), "Reset barrier command allocator");
        check(commands->Reset(allocator.Get(), nullptr), "Reset barrier command list");
        commands->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
        check(commands->Close(), "Close barrier command list");
        execute(commands.Get());
        signal(complete);
        wait_for(complete);
        return complete;
    }

    void wait_idle() {
        wait_copy_idle();
        const std::lock_guard lock(queue_mutex);
        check(queue_error, "D3D12 queue submission");
        wait_for(sequence.load());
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
                      CopyCompletion completion = CopyCompletion::Completed,
                      std::initializer_list<UINT64> copy_deps = {}, UINT64* out_fence = nullptr) {
        D3D12_TEXTURE_COPY_LOCATION image{};
        image.pResource = texture.Get();
        image.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        image.SubresourceIndex = mip;
        D3D12_TEXTURE_COPY_LOCATION linear{};
        linear.pResource = staging.Get();
        linear.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        linear.PlacedFootprint = footprint;
        const bool upload = copy_state == D3D12_RESOURCE_STATE_COPY_DEST;
        const auto f = submit_copy(texture, staging, copy_state, [&](ID3D12GraphicsCommandList* list) {
            list->CopyTextureRegion(upload ? &image : &linear, 0, 0, 0, upload ? &linear : &image, nullptr);
        }, completion, mip, copy_deps);
        if (out_fence) {
            *out_fence = f;
        }
    }

    void copy_texture_region(
        const ComPtr<ID3D12Resource>& source, UINT source_mip, TextureRegion2D region,
        const ComPtr<ID3D12Resource>& destination, UINT destination_mip, UINT destination_x, UINT destination_y,
        std::initializer_list<UINT64> copy_deps = {}, UINT64* out_fence = nullptr) {
        const auto f = submit_transfer(source, destination, [&](ID3D12GraphicsCommandList* list) {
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
        }, CopyCompletion::Completed, copy_deps);
        if (out_fence) {
            *out_fence = f;
        }
    }

    void copy_reinterpret(const ComPtr<ID3D12Resource>& source, UINT source_mip,
                          const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& source_fp,
                          const ComPtr<ID3D12Resource>& destination, UINT destination_mip,
                          const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& dest_fp,
                          std::size_t staging_bytes,
                          std::initializer_list<UINT64> copy_deps = {}, UINT64* out_fence = nullptr) {
        const auto staging = allocate_buffer(staging_bytes, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
        const auto f = submit_transfer(source, destination, [&](ID3D12GraphicsCommandList* list) {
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
        }, CopyCompletion::Completed, copy_deps);
        if (out_fence) {
            *out_fence = f;
        }
    }

    void clear_depth(const ComPtr<ID3D12Resource>& depth_target, float depth_value,
                     std::initializer_list<UINT64> copy_deps = {}, UINT64* out_fence = nullptr) {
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
        const auto f = submit_transfer(depth_target, depth_target, [&](ID3D12GraphicsCommandList* list) {
            const auto to_write = transition(
                depth_target.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_DEPTH_WRITE, 0);
            list->ResourceBarrier(1, &to_write);
            list->ClearDepthStencilView(dsv_handle, D3D12_CLEAR_FLAG_DEPTH, depth_value, 0, 0, nullptr);
            const auto to_common = transition(
                depth_target.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COMMON, 0);
            list->ResourceBarrier(1, &to_common);
        }, CopyCompletion::Completed, copy_deps);
        if (out_fence) {
            *out_fence = f;
        }
    }
};

// One open recording on a runtime-supplied list. It keeps the Device alive through the list's
// lifetime and retains every referenced allocation until the submission fence completes.
struct ExternalRecording::RecordingState {
    struct Pending {
        ExternalRecordReceipt record;
        std::shared_ptr<const void> token;
        std::function<void(UINT64)> apply_fence;
    };

    Device* device = nullptr;
    ID3D12GraphicsCommandList* list = nullptr;
    std::uint64_t list_id = 0;
    std::vector<Pending> pending;
    // COPY-queue fence values that must complete before this list may run on DIRECT.
    std::vector<UINT64> copy_dependencies;
    bool submitted = false;
    bool abandoned = false;
};

struct Device::Buffer::Resource {
    std::shared_ptr<State> owner;
    ComPtr<ID3D12Resource> buffer;
    std::size_t size;
    SuballocationBlock block{};
    std::uint64_t vram_id = 0;
    mutable D3D12_RESOURCE_STATES current_state = D3D12_RESOURCE_STATE_COMMON;
    mutable UINT64 pending_copy_fence = 0;
    mutable UINT64 last_direct_fence = 0;

    ~Resource() {
        if (owner) {
            owner->retire_resource(vram_id, last_direct_fence, pending_copy_fence);
        }
        if (owner) {
            owner->release_vram_allocation(vram_id, block, last_direct_fence, pending_copy_fence, std::move(buffer));
        }
    }
};

struct Device::Texture2D::Resource {
    struct MipTarget {
        ID3D12Resource* resource = nullptr;
        UINT subresource = 0;
        std::uint64_t vram_id = 0;
        const SuballocationBlock* block = nullptr;
    };

    std::shared_ptr<State> owner;
    ComPtr<ID3D12Resource> texture;  // mips [0, head_mips)
    ComPtr<ID3D12Resource> tail;     // mips [head_mips, total_mips), always resident
    mutable std::vector<TextureSubresource> mips;
    // 1 once a write defines the whole mip. Eviction or reallocation clears it.
    mutable std::vector<std::uint8_t> mip_valid;
    TextureUsage usage{};
    TextureFormat format{};
    D3D12_RESOURCE_DESC desc{};
    SuballocationBlock block{};
    SuballocationBlock tail_block{};
    std::uint64_t vram_id = 0;
    std::uint64_t tail_vram_id = 0;
    std::uint64_t head_bytes = 0;
    std::uint64_t tail_bytes = 0;
    UINT head_mips = 0;
    UINT total_mips = 0;
    bool head_resident = true;
    bool pinned = false;
    // Direct and Copy fence tracking split cleanly between head (`texture`) and `tail` so
    // evicting the high-resolution head neither waits on nor drops tail GPU work, and
    // `*_copy_fence` preserves lifetime dependencies even after Direct queues a GPU Wait.
    mutable UINT64 head_pending_copy_fence = 0;
    mutable UINT64 head_copy_fence = 0;
    mutable UINT64 head_direct_fence = 0;
    mutable UINT64 tail_pending_copy_fence = 0;
    mutable UINT64 tail_copy_fence = 0;
    mutable UINT64 tail_direct_fence = 0;
    mutable bool head_fence_unknown = false;
    mutable bool tail_fence_unknown = false;
    // Bumped whenever the bytes behind mip 0 change (evict/promote), so a cached descriptor is
    // rewritten instead of sampling a freed or recycled resource.
    std::uint64_t descriptor_epoch = 1ULL;
    mutable std::uint32_t srv_page = 0;
    mutable std::uint32_t srv_index = 0xFFFFFFFFU;
    mutable std::uint32_t srv_generation = 0;
    mutable std::uint64_t srv_epoch = 0ULL;
    mutable UINT srv_mip = 0xFFFFFFFFU;
    mutable DXGI_FORMAT srv_format = DXGI_FORMAT_UNKNOWN;
    mutable ID3D12Resource* srv_resource = nullptr;

    [[nodiscard]] bool streams_mips() const noexcept { return tail != nullptr; }

    [[nodiscard]] bool mip_in_tail(UINT mip) const noexcept { return streams_mips() && mip >= head_mips; }

    [[nodiscard]] bool mip_evicted(UINT mip) const noexcept {
        return streams_mips() && !head_resident && mip < head_mips;
    }

    [[nodiscard]] UINT64& pending_copy_for(bool in_tail) const noexcept {
        return in_tail ? tail_pending_copy_fence : head_pending_copy_fence;
    }

    [[nodiscard]] UINT64& copy_fence_for(bool in_tail) const noexcept {
        return in_tail ? tail_copy_fence : head_copy_fence;
    }

    [[nodiscard]] UINT64& direct_fence_for(bool in_tail) const noexcept {
        return in_tail ? tail_direct_fence : head_direct_fence;
    }

    [[nodiscard]] bool& fence_unknown_for(bool in_tail) const noexcept {
        return in_tail ? tail_fence_unknown : head_fence_unknown;
    }

    void record_copy(bool in_tail, UINT64 fence_value, bool synchronous) const noexcept {
        if (synchronous) {
            pending_copy_for(in_tail) = 0ULL;
            if (fence_value > 0ULL && copy_fence_for(in_tail) <= fence_value) {
                copy_fence_for(in_tail) = 0ULL;
            }
            return;
        }
        if (fence_value == 0ULL || fence_value == (std::numeric_limits<UINT64>::max)()) {
            fence_unknown_for(in_tail) = true;
            return;
        }
        pending_copy_for(in_tail) = std::max(pending_copy_for(in_tail), fence_value);
        copy_fence_for(in_tail) = std::max(copy_fence_for(in_tail), fence_value);
    }

    void record_direct(bool in_tail, UINT64 fence_value) const noexcept {
        pending_copy_for(in_tail) = 0ULL;
        if (fence_value == 0ULL || fence_value == (std::numeric_limits<UINT64>::max)()) {
            fence_unknown_for(in_tail) = true;
            return;
        }
        direct_fence_for(in_tail) = std::max(direct_fence_for(in_tail), fence_value);
    }

    [[nodiscard]] UINT64 max_direct_fence() const noexcept {
        return std::max(head_direct_fence, tail_direct_fence);
    }

    [[nodiscard]] MipTarget target_for(UINT mip) const noexcept {
        if (mip_in_tail(mip)) {
            return {tail.Get(), static_cast<UINT>(mip - head_mips), tail_vram_id, &tail_block};
        }
        return {texture.Get(), mip, vram_id, &block};
    }

    void require_resident_mip(UINT mip) const;

    ~Resource() {
        if (owner && (head_fence_unknown || tail_fence_unknown) &&
            SUCCEEDED(owner->device->GetDeviceRemovedReason())) {
            try {
                owner->wait_idle();
            } catch (...) {
                // A removed device cannot execute the work. A live device still needs proof.
                if (SUCCEEDED(owner->device->GetDeviceRemovedReason())) {
                    std::terminate();
                }
            }
        }
        if (owner) {
            owner->release_texture_srv(*this);
        }
        const bool split = streams_mips();
        if (owner && vram_id != 0ULL && !head_fence_unknown) {
            owner->retire_resource(vram_id, head_direct_fence, head_copy_fence);
        }
        if (owner && tail_vram_id != 0ULL && !tail_fence_unknown) {
            owner->retire_resource(tail_vram_id, tail_direct_fence, tail_copy_fence);
        }
        if (owner) {
            if (vram_id != 0ULL) {
                owner->release_vram_allocation(
                    vram_id, block, head_fence_unknown ? 0ULL : head_direct_fence,
                    head_fence_unknown ? 0ULL : head_copy_fence, std::move(texture));
            }
            if (tail_vram_id != 0ULL) {
                owner->release_vram_allocation(
                    tail_vram_id, tail_block, tail_fence_unknown ? 0ULL : tail_direct_fence,
                    tail_fence_unknown ? 0ULL : tail_copy_fence, std::move(tail));
            }
        }
        if (owner && split) {
            owner->unregister_streaming_texture(this);
            owner->streaming_texture_count.fetch_sub(1ULL);
            if (!head_resident) {
                owner->streaming_evicted_count.fetch_sub(1ULL);
            }
        }
    }
};

#if defined(PROJECT6_COPY_FAULT_TESTING)
void detail::DeviceTestAccess::mark_head_fence_unknown(const Device& device,
                                                        const Device::Texture2D& texture) {
    (void)device.check_texture(texture);
    texture.resource_->head_fence_unknown = true;
}
#endif

void Device::Texture2D::Resource::require_resident_mip(UINT mip) const {
    if (mip >= mips.size()) {
        throw std::out_of_range("Texture mip index exceeds the texture mip chain");
    }
    if (mip_evicted(mip)) {
        throw std::logic_error(
            "Texture mip is evicted: call promote_texture_mips and re-upload the high-resolution mips");
    }
}

detail::DescriptorPool::Lease Device::State::acquire_source_descriptor() {
    const UINT64 completed = fence ? fence->GetCompletedValue() : 0ULL;
    if (const auto lease = descriptor_pool->try_acquire(1U, completed)) {
        return *lease;
    }
    // Nothing was recyclable: drain the direct queue, which also proves no recorded draw still
    // reads a released descriptor, then retry once before reporting exhaustion.
    wait_idle();
    if (const auto lease = descriptor_pool->try_acquire(1U, fence->GetCompletedValue())) {
        return *lease;
    }
    throw std::logic_error(
        "Descriptor pool exhausted after draining the queue; raise the pool capacity or release textures");
}

D3D12_CPU_DESCRIPTOR_HANDLE Device::State::source_srv(Device::Texture2D::Resource& texture,
                                                     ID3D12Resource* resource, UINT mip,
                                                     DXGI_FORMAT format) {
    if (!resource) {
        throw std::logic_error("Descriptor source resource is null");
    }
    const detail::DescriptorPool::Lease cached{texture.srv_page, texture.srv_index, 1U,
                                               texture.srv_generation};
    if (texture.srv_index != kInvalidDescriptor && texture.srv_epoch == texture.descriptor_epoch &&
        texture.srv_mip == mip && texture.srv_format == format && texture.srv_resource == resource) {
        descriptor_reuses.fetch_add(1ULL);
        return descriptor_pool->cpu(cached);
    }
    if (texture.srv_index == kInvalidDescriptor) {
        const auto lease = acquire_source_descriptor();
        texture.srv_page = lease.page;
        texture.srv_index = lease.index;
        texture.srv_generation = lease.generation;
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = format;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture2D.MostDetailedMip = mip;
    view.Texture2D.MipLevels = 1;
    const detail::DescriptorPool::Lease lease{texture.srv_page, texture.srv_index, 1U,
                                              texture.srv_generation};
    device->CreateShaderResourceView(resource, &view, descriptor_pool->cpu(lease));
    texture.srv_epoch = texture.descriptor_epoch;
    texture.srv_mip = mip;
    texture.srv_format = format;
    texture.srv_resource = resource;
    descriptor_updates.fetch_add(1ULL);
    return descriptor_pool->cpu(lease);
}

void Device::State::release_texture_srv(Device::Texture2D::Resource& texture) {
    if (!descriptor_pool || texture.srv_index == kInvalidDescriptor) {
        return;
    }
    descriptor_pool->release(
        {texture.srv_page, texture.srv_index, 1U, texture.srv_generation},
        texture.max_direct_fence());
    texture.srv_index = kInvalidDescriptor;
    texture.srv_generation = 0U;
    texture.srv_resource = nullptr;
    descriptor_releases.fetch_add(1ULL);
}

struct Device::WindowSurface::Resource {
    std::shared_ptr<State> owner;
    ComPtr<IDXGISwapChain3> swap_chain;
    HWND window;
    DWORD thread;
    std::uint32_t width;
    std::uint32_t height;
};

struct Device::MappedBuffer::Resource {
    std::shared_ptr<State> owner;
    ComPtr<ID3D12Resource> resource;
    std::size_t size = 0;
    bool upload = true;
    std::byte* mapped = nullptr;
    mutable std::mutex mutex;
    mutable project6::memory::DirtyRegionTracker dirty;
    mutable std::uint64_t flush_generation = 0;

    ~Resource() {
        if (!resource) {
            return;
        }
        // A persistent map must be released before the resource; UPLOAD mappings declare that the
        // CPU wrote the whole buffer, READBACK mappings declare that the CPU wrote nothing.
        if (!upload) {
            const D3D12_RANGE no_writes{0, 0};
            (void)resource->Unmap(0, &no_writes);
        } else {
            (void)resource->Unmap(0, nullptr);
        }
        mapped = nullptr;
        resource.Reset();
    }
};

Device::Buffer::Buffer(std::shared_ptr<Resource> resource) : resource_(std::move(resource)) {}

std::uint64_t Device::Buffer::resource_id() const noexcept {
    return resource_ ? resource_->vram_id : 0ULL;
}

std::uint32_t Device::Buffer::generation() const noexcept {
    // One allocation identity per resource id; heap addresses are reused only behind a new id.
    return resource_ ? 1U : 0U;
}

std::uint64_t Device::Buffer::gpu_virtual_address() const noexcept {
    return (resource_ && resource_->buffer) ? resource_->buffer->GetGPUVirtualAddress() : 0ULL;
}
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

std::uint32_t Device::Texture2D::mip_levels() const noexcept {
    return resource_ ? resource_->total_mips : 0U;
}

std::uint32_t Device::Texture2D::resident_mip_count() const noexcept {
    return resource_ && resource_->head_resident ? resource_->head_mips : 0U;
}

bool Device::Texture2D::high_mips_resident() const noexcept {
    return resource_ ? resource_->head_resident : false;
}

std::uint64_t Device::Texture2D::high_mip_bytes() const noexcept {
    return resource_ && resource_->head_resident ? resource_->head_bytes : 0ULL;
}

ID3D12Resource* Device::Texture2D::active_native_resource() const noexcept {
    if (!resource_) {
        return nullptr;
    }
    if (resource_->streams_mips() && !resource_->head_resident) {
        return resource_->tail.Get();
    }
    return resource_->texture.Get();
}

std::uint32_t Device::Texture2D::active_mip_offset() const noexcept {
    if (!resource_) {
        return 0U;
    }
    return (resource_->streams_mips() && !resource_->head_resident) ? resource_->head_mips : 0U;
}

std::uint32_t Device::Texture2D::active_mip_count() const noexcept {
    if (!resource_) {
        return 0U;
    }
    if (resource_->streams_mips()) {
        return resource_->head_resident ? resource_->head_mips
                                        : (resource_->total_mips - resource_->head_mips);
    }
    return resource_->total_mips;
}

std::uint64_t Device::Texture2D::total_resident_bytes() const noexcept {
    if (!resource_) {
        return 0ULL;
    }
    return (resource_->head_resident ? resource_->head_bytes : 0ULL) + resource_->tail_bytes;
}

Device::WindowSurface::WindowSurface(std::unique_ptr<Resource> resource) : resource_(std::move(resource)) {}
Device::WindowSurface::WindowSurface(WindowSurface&&) noexcept = default;
Device::WindowSurface& Device::WindowSurface::operator=(WindowSurface&&) noexcept = default;
Device::WindowSurface::~WindowSurface() = default;

Device::MappedBuffer::MappedBuffer(std::unique_ptr<Resource> resource) : resource_(std::move(resource)) {}
Device::MappedBuffer::MappedBuffer(MappedBuffer&&) noexcept = default;
Device::MappedBuffer& Device::MappedBuffer::operator=(MappedBuffer&&) noexcept = default;
Device::MappedBuffer::~MappedBuffer() = default;

std::size_t Device::MappedBuffer::size() const noexcept {
    return resource_ ? resource_->size : 0U;
}

std::byte* Device::MappedBuffer::data() const noexcept {
    return resource_ ? resource_->mapped : nullptr;
}

std::span<std::byte> Device::MappedBuffer::bytes() const noexcept {
    return {data(), size()};
}

bool Device::MappedBuffer::persistent_upload() const noexcept {
    return resource_ != nullptr && resource_->upload;
}

void Device::MappedBuffer::mark_dirty(std::size_t offset, std::size_t bytes) const {
    if (!resource_) {
        throw std::logic_error("MappedBuffer is empty");
    }
    if (!resource_->upload) {
        throw std::logic_error("A readback mapping has no CPU writes to track");
    }
    const std::lock_guard lock(resource_->mutex);
    resource_->dirty.mark(offset, bytes, resource_->size);
}

void Device::MappedBuffer::mark_all_dirty() const {
    if (!resource_) {
        throw std::logic_error("MappedBuffer is empty");
    }
    if (!resource_->upload) {
        throw std::logic_error("A readback mapping has no CPU writes to track");
    }
    const std::lock_guard lock(resource_->mutex);
    resource_->dirty.mark_all(resource_->size);
}

std::size_t Device::MappedBuffer::pending_dirty_bytes() const noexcept {
    if (!resource_) {
        return 0U;
    }
    const std::lock_guard lock(resource_->mutex);
    return resource_->dirty.dirty_bytes();
}

std::size_t Device::MappedBuffer::lowest_dirty_offset() const noexcept {
    if (!resource_) {
        return 0U;
    }
    const std::lock_guard lock(resource_->mutex);
    return resource_->dirty.lowest_offset();
}

std::size_t Device::MappedBuffer::highest_dirty_offset() const noexcept {
    if (!resource_) {
        return 0U;
    }
    const std::lock_guard lock(resource_->mutex);
    return resource_->dirty.highest_offset();
}

std::uint64_t Device::MappedBuffer::flush() const {
    if (!resource_) {
        throw std::logic_error("MappedBuffer is empty");
    }
    const std::lock_guard lock(resource_->mutex);
    if (!resource_->dirty.empty()) {
        resource_->dirty.clear();
        ++resource_->flush_generation;
    }
    return resource_->flush_generation;
}

std::uint64_t Device::MappedBuffer::flush_generation() const noexcept {
    if (!resource_) {
        return 0U;
    }
    const std::lock_guard lock(resource_->mutex);
    return resource_->flush_generation;
}

Device::Device(Adapter adapter) : state_(std::make_shared<State>(adapter)) {}
Device::Device(Adapter adapter, std::span<const std::byte> initial_pipeline_cache)
    : state_(std::make_shared<State>(adapter, DeviceOptions{}, initial_pipeline_cache)) {}
Device::Device(Adapter adapter, const DeviceOptions& options, std::span<const std::byte> initial_pipeline_cache)
    : state_(std::make_shared<State>(adapter, options, initial_pipeline_cache)) {}
Device::Device(std::shared_ptr<State> state) noexcept : state_(std::move(state)) {}
Device::~Device() = default;

Device Device::adopt(Adapter expected_adapter, const ExternalDeviceContract& contract,
                     const DeviceOptions& options, std::span<const std::byte> initial_pipeline_cache) {
    return Device(std::make_shared<State>(expected_adapter, contract, options, initial_pipeline_cache));
}

bool Device::is_external_device() const noexcept {
    return state_->external_device;
}

ExternalRecording::ExternalRecording(std::shared_ptr<RecordingState> state) noexcept
    : state_(std::move(state)) {}
ExternalRecording::ExternalRecording(ExternalRecording&&) noexcept = default;
ExternalRecording& ExternalRecording::operator=(ExternalRecording&&) noexcept = default;
ExternalRecording::~ExternalRecording() = default;

bool ExternalRecording::submitted() const noexcept {
    return state_ && state_->submitted;
}

std::uint64_t ExternalRecording::command_list_id() const noexcept {
    return state_ ? state_->list_id : 0ULL;
}

void ExternalRecording::abandon() noexcept {
    if (!state_) {
        return;
    }
    state_->pending.clear();
    state_->abandoned = true;
}

ExternalRecordReceipt ExternalRecording::record_buffer(const Device::Buffer& buffer,
                                                       ExternalRootBinding binding,
                                                       std::uint32_t root_parameter,
                                                       std::uint64_t offset, std::uint64_t bytes) {
    if (!state_ || state_->device == nullptr || state_->list == nullptr) {
        throw std::logic_error("External recording has no command list");
    }
    if (state_->submitted) {
        throw std::logic_error("External recording was already submitted");
    }
    if (state_->abandoned) {
        throw std::logic_error("External recording was abandoned");
    }
    auto& state = *state_->device->state_;
    ComPtr<ID3D12DeviceChild> child;
    check(state_->list->QueryInterface(IID_PPV_ARGS(child.GetAddressOf())),
          "QueryInterface external command list device");
    ComPtr<ID3D12Device> list_device;
    check(child->GetDevice(IID_PPV_ARGS(list_device.GetAddressOf())),
          "GetDevice from external command list");
    if (list_device.Get() != state.device.Get()) {
        throw std::invalid_argument(
            "Command list belongs to a different D3D12 device than this RHI device");
    }
    if (!buffer.resource_ || buffer.resource_->owner != state_->device->state_) {
        throw std::invalid_argument("Buffer does not belong to this RHI device");
    }
    if (root_parameter >= 64U) {
        throw std::out_of_range("Root parameter index must be below the D3D12 maximum of 64");
    }

    const auto& resource = *buffer.resource_;
    const std::uint64_t size = resource.size;
    if (offset > size) {
        throw std::out_of_range("External buffer binding offset is out of bounds");
    }
    const std::uint64_t extent = bytes == 0ULL ? size - offset : bytes;
    if (extent == 0ULL || extent > size - offset) {
        throw std::out_of_range("External buffer binding range is empty or out of bounds");
    }
    const std::uint64_t alignment = binding == ExternalRootBinding::ConstantBufferView ? 256ULL : 4ULL;
    if (offset % alignment != 0ULL) {
        throw std::invalid_argument("External buffer binding offset violates root descriptor alignment");
    }

    D3D12_RESOURCE_STATES required = D3D12_RESOURCE_STATE_COMMON;
    switch (binding) {
    case ExternalRootBinding::ShaderResourceView:
        required = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        break;
    case ExternalRootBinding::ConstantBufferView:
        required = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER;
        break;
    case ExternalRootBinding::UnorderedAccessView:
        required = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        break;
    }

    state.ensure_resident(resource.vram_id, resource.block);
    if (resource.pending_copy_fence > 0ULL) {
        state_->copy_dependencies.push_back(resource.pending_copy_fence);
    }
    if (resource.current_state != required) {
        auto barrier = transition(resource.buffer.Get(), resource.current_state, required);
        state_->list->ResourceBarrier(1, &barrier);
        resource.current_state = required;
    }

    const std::uint64_t gpu_address = resource.buffer->GetGPUVirtualAddress() + offset;
    switch (binding) {
    case ExternalRootBinding::ShaderResourceView:
        state_->list->SetGraphicsRootShaderResourceView(root_parameter, gpu_address);
        break;
    case ExternalRootBinding::ConstantBufferView:
        state_->list->SetGraphicsRootConstantBufferView(root_parameter, gpu_address);
        break;
    case ExternalRootBinding::UnorderedAccessView:
        state_->list->SetGraphicsRootUnorderedAccessView(root_parameter, gpu_address);
        break;
    }

    ExternalRecordReceipt receipt{};
    receipt.command_list_id = state_->list_id;
    receipt.resource_id = resource.vram_id;
    receipt.generation = 1U;
    receipt.gpu_address = gpu_address;
    receipt.bytes = extent;
    receipt.root_parameter = root_parameter;
    receipt.binding = binding;
    receipt.recorded = true;

    auto* tracked = const_cast<Device::Buffer::Resource*>(&resource);
    state_->pending.push_back(RecordingState::Pending{
        receipt, std::shared_ptr<const void>(buffer.resource_),
        [tracked](UINT64 fence) {
            tracked->last_direct_fence = std::max(tracked->last_direct_fence, fence);
        }});
    return receipt;
}

ExternalRecordReceipt ExternalRecording::bind_buffer_srv(const Device::Buffer& buffer,
                                                         std::uint32_t root_parameter) {
    return record_buffer(buffer, ExternalRootBinding::ShaderResourceView, root_parameter, 0ULL,
                         static_cast<std::uint64_t>(buffer.size()));
}

ExternalRecordReceipt ExternalRecording::bind_buffer_cbv(const Device::Buffer& buffer,
                                                         std::uint32_t root_parameter,
                                                         std::uint64_t offset, std::uint64_t bytes) {
    return record_buffer(buffer, ExternalRootBinding::ConstantBufferView, root_parameter, offset, bytes);
}

ExternalRecordReceipt ExternalRecording::bind_buffer_uav(const Device::Buffer& buffer,
                                                         std::uint32_t root_parameter,
                                                         std::uint64_t offset, std::uint64_t bytes) {
    return record_buffer(buffer, ExternalRootBinding::UnorderedAccessView, root_parameter, offset, bytes);
}

SubmissionReceipt ExternalRecording::submit() {
    if (!state_ || state_->device == nullptr || state_->list == nullptr) {
        throw std::logic_error("External recording has no command list");
    }
    if (state_->submitted) {
        throw std::logic_error("External recording was already submitted");
    }
    if (state_->abandoned) {
        throw std::logic_error("External recording was abandoned");
    }
    auto& state = *state_->device->state_;
    ComPtr<ID3D12DeviceChild> child;
    check(state_->list->QueryInterface(IID_PPV_ARGS(child.GetAddressOf())),
          "QueryInterface external command list device");
    ComPtr<ID3D12Device> list_device;
    check(child->GetDevice(IID_PPV_ARGS(list_device.GetAddressOf())),
          "GetDevice from external command list");
    if (list_device.Get() != state.device.Get()) {
        throw std::invalid_argument(
            "Command list belongs to a different D3D12 device than this RHI device");
    }

    const std::lock_guard lock(state.queue_mutex);
    check(state.queue_error, "D3D12 queue submission");
    state.wait_for_copy_dependencies_locked(
        std::span<const UINT64>(state_->copy_dependencies.data(), state_->copy_dependencies.size()));
    const UINT64 complete = state.next_completion();
    state.execute(state_->list);
    state.signal(complete);

    SubmissionReceipt receipt{};
    receipt.submission_id = state.next_submission_id++;
    receipt.device_luid = state.adapter_info.luid;
    receipt.queue_identity = "direct-0";
    receipt.queue_type = "direct";
    receipt.command_list_id = state_->list_id;
    receipt.fence_value = complete;
    receipt.recorded = true;
    receipt.submitted = true;

    std::vector<std::shared_ptr<const void>> tokens;
    tokens.reserve(state_->pending.size());
    for (auto& pending : state_->pending) {
        receipt.resources.push_back(SubmissionResourceRef{
            pending.record.resource_id, pending.record.generation, pending.record.gpu_address,
            pending.record.bytes});
        if (pending.apply_fence) {
            pending.apply_fence(complete);
        }
        tokens.push_back(std::move(pending.token));
    }
    state_->pending.clear();
    state_->submitted = true;

    state.prune_external_locked();
    state.external_receipts.push_back(receipt);
    while (state.external_receipts.size() > 64U) {
        state.external_receipts.pop_front();
    }
    state.external_inflight.push_back(
        Device::State::ExternalInflight{receipt, std::move(tokens)});
    ++state.external_submissions;
    return receipt;
}

ExternalRecording Device::create_external_recording(ID3D12GraphicsCommandList& list) {
    ComPtr<ID3D12DeviceChild> child;
    check(list.QueryInterface(IID_PPV_ARGS(child.GetAddressOf())),
          "QueryInterface external command list device");
    ComPtr<ID3D12Device> list_device;
    check(child->GetDevice(IID_PPV_ARGS(list_device.GetAddressOf())),
          "GetDevice from external command list");
    if (list_device.Get() != state_->device.Get()) {
        throw std::invalid_argument(
            "Command list belongs to a different D3D12 device than this RHI device");
    }
    auto recording = std::make_shared<ExternalRecording::RecordingState>();
    recording->device = this;
    recording->list = &list;
    recording->list_id = state_->next_command_list_id++;
    return ExternalRecording(std::move(recording));
}

std::uint64_t Device::ensure_buffer_copy_synced_for_direct(const Buffer& buffer) const {
    if (!buffer.resource_ || buffer.resource_->owner != state_) {
        throw std::invalid_argument("Buffer does not belong to this RHI device");
    }
    const auto& resource = *buffer.resource_;
    const std::lock_guard lock(state_->queue_mutex);
    check(state_->queue_error, "D3D12 queue submission");
    const UINT64 dep = resource.pending_copy_fence;
    if (dep == 0ULL) {
        return 0ULL;
    }
    const UINT64 completed_cp = state_->copy_queue_fence ? state_->copy_queue_fence->GetCompletedValue() : 0ULL;
    if (dep > completed_cp) {
        state_->wait_for_copy_dependencies_locked(std::span<const UINT64>(&dep, 1U));
        resource.pending_copy_fence = 0ULL;
        return dep;
    }
    resource.pending_copy_fence = 0ULL;
    return 0ULL;
}

std::uint64_t Device::signal_external_direct_submission(const Buffer& buffer) const {
    if (!buffer.resource_ || buffer.resource_->owner != state_) {
        throw std::invalid_argument("Buffer does not belong to this RHI device");
    }
    const auto& resource = *buffer.resource_;
    const std::lock_guard lock(state_->queue_mutex);
    check(state_->queue_error, "D3D12 queue submission");
    const UINT64 complete = state_->next_completion();
    state_->signal(complete);
    resource.last_direct_fence = std::max(resource.last_direct_fence, complete);
    return complete;
}

SubmissionReceipt Device::last_submission_receipt() const {
    return state_->last_submission_receipt();
}

bool Device::submission_complete(std::uint64_t submission_id) const {
    return state_->submission_complete(submission_id);
}

std::uint64_t Device::external_submission_count() const noexcept {
    return state_->external_submissions.load();
}

QueueSyncStats Device::queue_sync_stats() const noexcept {
    return state_->queue_sync_stats();
}

std::vector<std::byte> Device::export_blit_pipeline_cache() const {
    return state_->export_blit_pipeline_cache();
}

PipelineCacheStats Device::pipeline_cache_stats() const {
    return state_->pipeline_cache_stats();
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

std::string Device::capture_dred_diagnostics() const {
    if (!state_ || !state_->device) {
        return "device=null";
    }
    const HRESULT reason = state_->device->GetDeviceRemovedReason();
    std::ostringstream out;
    out << "device_removed_reason=0x" << std::hex << static_cast<std::uint32_t>(reason) << std::dec;
    if (SUCCEEDED(reason)) {
        out << " (healthy)";
        return out.str();
    }
    ComPtr<ID3D12DeviceRemovedExtendedData> dred;
    if (FAILED(state_->device.As(&dred))) {
        out << " dred=unavailable";
        return out.str();
    }
    D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT breadcrumbs{};
    if (SUCCEEDED(dred->GetAutoBreadcrumbsOutput(&breadcrumbs))) {
        std::size_t node_count = 0;
        const auto* node = breadcrumbs.pHeadAutoBreadcrumbNode;
        while (node && node_count < 8U) {
            const UINT completed = node->pLastBreadcrumbValue ? *node->pLastBreadcrumbValue : 0U;
            out << " node[" << node_count << "](ops=" << node->BreadcrumbCount
                << ",done=" << completed << ")";
            node = node->pNext;
            ++node_count;
        }
        if (node_count == 0U) {
            out << " breadcrumbs=empty";
        }
    } else {
        out << " breadcrumbs=unavailable";
    }
    D3D12_DRED_PAGE_FAULT_OUTPUT page_fault{};
    if (SUCCEEDED(dred->GetPageFaultAllocationOutput(&page_fault))) {
        out << " page_fault_va=0x" << std::hex << page_fault.PageFaultVA << std::dec;
    }
    return out.str();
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
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = bytes;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    auto res = std::make_shared<Buffer::Resource>();
    res->owner = state_;
    res->size = bytes;
    std::uint64_t allocated_bytes = 0;
    res->buffer = state_->allocate_managed(
        desc, HeapKind::Buffers, D3D12_RESOURCE_STATE_COMMON, nullptr, 1U,
        res->block, res->vram_id, allocated_bytes);
    return Buffer(std::move(res));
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

std::uint64_t Device::upload_buffer_range(
    const Buffer& destination, std::size_t offset, std::span<const std::byte> bytes, bool synchronous) const {
    const auto& resource = check_range(destination, offset, bytes.size());
    state_->ensure_resident(resource.vram_id, resource.block);
    if (resource.current_state != D3D12_RESOURCE_STATE_COMMON) {
        transition_buffer(destination, ResourceState::Common);
    }
    const UINT64 copy_done = state_->submit_async_copy(
        resource.buffer, resource.last_direct_fence, bytes.size(), 16U, synchronous,
        [&](std::byte* mapped) {
            std::memcpy(mapped, bytes.data(), bytes.size());
        },
        [&](ID3D12GraphicsCommandList* list, ID3D12Resource* staging, std::size_t staging_offset) {
            list->CopyBufferRegion(resource.buffer.Get(), offset, staging, staging_offset, bytes.size());
        });
    resource.pending_copy_fence = synchronous ? 0ULL : copy_done;
    return copy_done;
}

void Device::upload(const Buffer& destination, std::size_t offset, std::span<const std::byte> bytes) const {
    (void)upload_with_copy_fence(destination, offset, bytes);
}

std::uint64_t Device::upload_with_copy_fence(
    const Buffer& destination, std::size_t offset, std::span<const std::byte> bytes) const {
    return upload_buffer_range(destination, offset, bytes, true);
}

void Device::enqueue_upload(const Buffer& destination, std::size_t offset, std::span<const std::byte> bytes) const {
    upload_buffer_range(destination, offset, bytes, false);
}

std::vector<std::byte> Device::readback(const Buffer& source, std::size_t offset, std::size_t bytes) const {
    const auto& resource = check_range(source, offset, bytes);
    state_->ensure_resident(resource.vram_id, resource.block);
    if (resource.current_state != D3D12_RESOURCE_STATE_COMMON) {
        transition_buffer(source, ResourceState::Common);
    }
    std::vector<std::byte> result(bytes);
    const auto staging = state_->allocate_buffer(bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    const UINT64 dep_copy = resource.pending_copy_fence;
    const auto df = state_->submit_copy(resource.buffer, staging, D3D12_RESOURCE_STATE_COPY_SOURCE,
        [&](ID3D12GraphicsCommandList* list) {
            list->CopyBufferRegion(staging.Get(), 0, resource.buffer.Get(), offset, bytes);
        }, CopyCompletion::Completed, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, {dep_copy});
    resource.pending_copy_fence = 0;
    resource.last_direct_fence = df;
    const D3D12_RANGE read{0, bytes};
    void* mapped = nullptr;
    check(staging->Map(0, &read, &mapped), "Map readback buffer");
    std::memcpy(result.data(), mapped, bytes);
    const D3D12_RANGE no_writes{0, 0};
    staging->Unmap(0, &no_writes);
    return result;
}

Device::MappedBuffer Device::create_mapped_upload_buffer(std::size_t bytes) const {
    if (bytes == 0U) {
        throw std::invalid_argument("A mapped upload buffer requires a nonzero size");
    }
    auto resource = std::make_unique<MappedBuffer::Resource>();
    resource->owner = state_;
    resource->size = bytes;
    resource->upload = true;
    resource->resource = state_->allocate_buffer(
        bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    const D3D12_RANGE no_reads{0, 0};
    void* mapped = nullptr;
    check(resource->resource->Map(0, &no_reads, &mapped), "Map persistent upload buffer");
    resource->mapped = static_cast<std::byte*>(mapped);
    return MappedBuffer(std::move(resource));
}

Device::MappedBuffer Device::create_mapped_readback_buffer(std::size_t bytes) const {
    if (bytes == 0U) {
        throw std::invalid_argument("A mapped readback buffer requires a nonzero size");
    }
    auto resource = std::make_unique<MappedBuffer::Resource>();
    resource->owner = state_;
    resource->size = bytes;
    resource->upload = false;
    resource->resource = state_->allocate_buffer(
        bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    const D3D12_RANGE read{0, bytes};
    void* mapped = nullptr;
    check(resource->resource->Map(0, &read, &mapped), "Map persistent readback buffer");
    resource->mapped = static_cast<std::byte*>(mapped);
    return MappedBuffer(std::move(resource));
}

std::vector<std::byte> Device::readback(const MappedBuffer& source, std::size_t offset, std::size_t bytes) const {
    if (!source.resource_ || source.resource_->owner != state_) {
        throw std::invalid_argument("MappedBuffer does not belong to this RHI device");
    }
    const auto& resource = *source.resource_;
    if (bytes == 0U || offset > resource.size || bytes > resource.size - offset) {
        throw std::out_of_range("Mapped buffer read range is empty or out of bounds");
    }
    std::vector<std::byte> result(bytes);
    if (!resource.upload) {
        // READBACK memory is CPU-visible only after the copy that produced it retired.
        state_->wait_idle();
        const std::lock_guard lock(resource.mutex);
        std::memcpy(result.data(), resource.mapped + offset, bytes);
        return result;
    }
    // Copy what the GPU reads through the COPY queue into READBACK memory, then read that.
    const auto staging = state_->allocate_buffer(
        bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    state_->submit_transfer(resource.resource, staging, [&](ID3D12GraphicsCommandList* list) {
        list->CopyBufferRegion(staging.Get(), 0, resource.resource.Get(), offset, bytes);
    });
    const D3D12_RANGE read{0, bytes};
    void* mapped = nullptr;
    check(staging->Map(0, &read, &mapped), "Map mapped-buffer readback staging");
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
    std::uint32_t mip_levels, std::uint32_t d3d12_initial_state) const {
    return create_texture2d_impl(
        width, height, format, usage, mip_levels, mip_levels, d3d12_initial_state);
}

Device::Texture2D Device::create_streaming_texture2d(
    std::uint32_t width, std::uint32_t height, TextureFormat format, std::uint32_t resident_mips,
    std::uint32_t mip_levels, std::uint32_t d3d12_initial_state) const {
    const auto max_mips = static_cast<std::uint32_t>(std::bit_width(std::max(width, height)));
    const std::uint32_t total = mip_levels == 0U ? max_mips : mip_levels;
    if (resident_mips == 0U || resident_mips >= total) {
        throw std::invalid_argument(
            "A streaming texture needs at least one resident mip and a non-empty mip tail");
    }
    return create_texture2d_impl(
        width, height, format, TextureUsage::Sampled, total, resident_mips, d3d12_initial_state);
}

Device::Texture2D Device::create_streaming_texture2d_tail(
    std::uint32_t width, std::uint32_t height, TextureFormat format,
    std::uint32_t head_mips, std::uint32_t mip_levels, std::uint32_t d3d12_initial_state) const {
    if (head_mips == 0U || head_mips >= mip_levels) {
        throw std::invalid_argument("A tail-only texture requires a non-empty head and tail");
    }
    return create_texture2d_impl(width, height, format, TextureUsage::Sampled, mip_levels,
                                 head_mips, d3d12_initial_state, false);
}

Device::Texture2D Device::create_texture2d_impl(
    std::uint32_t width, std::uint32_t height, TextureFormat format, TextureUsage usage,
    std::uint32_t mip_levels, std::uint32_t head_mips, std::uint32_t d3d12_initial_state,
    bool allocate_head) const {
    if (d3d12_initial_state != 0U && usage != TextureUsage::Sampled) {
        throw std::invalid_argument("An explicit initial state is only supported for sampled textures");
    }
    constexpr auto max_dimension = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    if (width == 0 || height == 0 || width > max_dimension || height > max_dimension) {
        throw std::invalid_argument("Texture dimensions exceed the D3D12 limits");
    }
    const auto max_mips = static_cast<std::uint32_t>(std::bit_width(std::max(width, height)));
    if (mip_levels == 0 || mip_levels > max_mips) {
        throw std::invalid_argument("Texture mip count must fit its base extent");
    }
    if (head_mips == 0U || head_mips > mip_levels) {
        throw std::invalid_argument("A texture needs at least one mip in its high-resolution resource");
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
    resource->mip_valid.assign(mip_levels, 0U);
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
    const HeapKind kind = (usage == TextureUsage::Sampled) ? HeapKind::NonRtDsTextures : HeapKind::RtDsTextures;
    const auto init_state = static_cast<D3D12_RESOURCE_STATES>(d3d12_initial_state);
    resource->desc = desc;
    resource->total_mips = mip_levels;
    resource->head_mips = head_mips;
    D3D12_RESOURCE_DESC head_desc = desc;
    head_desc.MipLevels = static_cast<UINT16>(head_mips);
    if (allocate_head) {
        const bool small_head = (usage == TextureUsage::Sampled) &&
            head_desc.Width <= 256U && head_desc.Height <= 256U;
        resource->texture = state_->allocate_managed(
            head_desc, kind, init_state, clear_ptr, head_mips,
            resource->block, resource->vram_id, resource->head_bytes, small_head);
        if (resource->block.is_valid() && usage != TextureUsage::Sampled) {
            state_->initialize_placed_texture(resource->texture, usage == TextureUsage::DepthStencil);
        }
    }
    if (head_mips < mip_levels) {
        D3D12_RESOURCE_DESC tail_desc = desc;
        tail_desc.Width = std::max(1u, width >> head_mips);
        tail_desc.Height = std::max(1u, height >> head_mips);
        tail_desc.MipLevels = static_cast<UINT16>(mip_levels - head_mips);
        std::uint64_t tail_bytes = 0;
        // Let the driver decide whether this small sampled mip chain qualifies for 4 KiB
        // placement alignment instead of consuming a full 64 KiB block per texture.
        const bool small_tail = (usage == TextureUsage::Sampled) &&
            tail_desc.Width <= 256U && tail_desc.Height <= 256U;
        resource->tail = state_->allocate_managed(
            tail_desc, kind, init_state, nullptr, mip_levels - head_mips,
            resource->tail_block, resource->tail_vram_id, tail_bytes, small_tail);
        resource->tail_bytes = tail_bytes;
        // The tail is the reason the texture stays sampleable while the high mips are gone, so it is
        // never a trim candidate.
        state_->residency.set_pinned(resource->tail_vram_id, true);
        ++state_->streaming_texture_count;
        if (!allocate_head) {
            resource->head_resident = false;
            ++state_->streaming_evicted_count;
        }
        state_->register_streaming_texture(resource.get());
    }
    for (auto& mip_sub : resource->mips) {
        mip_sub.current_state = init_state;
    }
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

void Device::enqueue_upload(const Texture2D& destination, std::span<const std::byte> pixels, std::uint32_t mip) const {
    const auto& texture = check_texture(destination);
    const auto& layout = texture.mips.at(mip);
    if (pixels.size() != layout.rows * layout.row_bytes) {
        throw std::invalid_argument("Tightly packed texture upload size must match the dimensions and format");
    }
    upload_texture_rows(texture, pixels.data(), layout.row_bytes, false, mip);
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

std::uint64_t Device::upload_texture_rows(const Texture2D::Resource& texture, const std::byte* pixels,
                                          std::size_t source_pitch, bool synchronous,
                                          std::uint32_t mip) const {
    texture.require_resident_mip(mip);
    const auto target = texture.target_for(mip);
    const bool in_tail = texture.mip_in_tail(mip);
    state_->ensure_resident(target.vram_id, *target.block);
    auto& layout = texture.mips[mip];
    if (layout.current_state != D3D12_RESOURCE_STATE_COMMON) {
        const UINT64 barrier_fence = state_->submit_barriers(
            {transition(target.resource, layout.current_state, D3D12_RESOURCE_STATE_COMMON,
                        target.subresource)},
            std::span<const UINT64>(&texture.pending_copy_for(in_tail), 1U));
        texture.record_direct(in_tail, barrier_fence);
        layout.current_state = D3D12_RESOURCE_STATE_COMMON;
    }
    const UINT64 copy_done = state_->submit_async_copy(
        target.resource, texture.direct_fence_for(in_tail), layout.staging_bytes,
        D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, synchronous,
        [&](std::byte* mapped) {
            auto* rows = mapped + static_cast<std::size_t>(layout.footprint.Offset);
            const std::size_t pitch = layout.footprint.Footprint.RowPitch;
            for (UINT row = 0; row < layout.rows; ++row) {
                std::memcpy(rows + row * pitch, pixels + row * source_pitch, layout.row_bytes);
            }
        },
        [&](ID3D12GraphicsCommandList* list, ID3D12Resource* staging, std::size_t staging_offset) {
            D3D12_TEXTURE_COPY_LOCATION image{};
            image.pResource = target.resource;
            image.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            image.SubresourceIndex = target.subresource;
            D3D12_TEXTURE_COPY_LOCATION linear{};
            linear.pResource = staging;
            linear.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            linear.PlacedFootprint = layout.footprint;
            linear.PlacedFootprint.Offset += staging_offset;
            list->CopyTextureRegion(&image, 0, 0, 0, &linear, nullptr);
        });
    texture.record_copy(in_tail, copy_done, synchronous);
    texture.mip_valid[mip] = 1U;
    return synchronous ? 0ULL : copy_done;
}

std::vector<std::byte> Device::readback(const Texture2D& source, std::uint32_t mip) const {
    const auto& texture = check_texture(source);
    texture.require_resident_mip(mip);
    if (texture.streams_mips() && !texture.mip_valid[mip]) {
        throw std::logic_error("Readback requires an initialized streaming mip");
    }
    const auto target = texture.target_for(mip);
    const bool in_tail = texture.mip_in_tail(mip);
    state_->ensure_resident(target.vram_id, *target.block);
    auto& layout = texture.mips.at(mip);
    if (layout.current_state != D3D12_RESOURCE_STATE_COMMON) {
        const UINT64 barrier_fence = state_->submit_barriers(
            {transition(target.resource, layout.current_state, D3D12_RESOURCE_STATE_COMMON,
                        target.subresource)},
            std::span<const UINT64>(&texture.pending_copy_for(in_tail), 1U));
        texture.record_direct(in_tail, barrier_fence);
        layout.current_state = D3D12_RESOURCE_STATE_COMMON;
    }
    std::vector<std::byte> pixels(layout.rows * layout.row_bytes);
    const auto staging = state_->allocate_buffer(
        layout.staging_bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    UINT64 df = 0;
    state_->copy_texture(target.resource, staging, target.subresource, layout.footprint,
                         D3D12_RESOURCE_STATE_COPY_SOURCE,
                         CopyCompletion::Completed, {texture.pending_copy_for(in_tail)}, &df);
    texture.record_direct(in_tail, df);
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
    input.require_resident_mip(source_mip);
    output.require_resident_mip(destination_mip);
    if (input.streams_mips() && !input.mip_valid[source_mip]) {
        throw std::logic_error("Texture copy requires an initialized streaming source mip");
    }
    const auto input_target = input.target_for(source_mip);
    const auto output_target = output.target_for(destination_mip);
    const bool in_tail = input.mip_in_tail(source_mip);
    const bool out_tail = output.mip_in_tail(destination_mip);
    state_->ensure_resident(input_target.vram_id, *input_target.block);
    state_->ensure_resident(output_target.vram_id, *output_target.block);
    if ((&input == &output && source_mip == destination_mip) || input.format != output.format) {
        throw std::invalid_argument("Texture region copy requires distinct subresources of the same format");
    }
    auto& from = input.mips.at(source_mip);
    auto& to = output.mips.at(destination_mip);
    if (from.current_state != D3D12_RESOURCE_STATE_COMMON ||
        to.current_state != D3D12_RESOURCE_STATE_COMMON) {
        std::vector<D3D12_RESOURCE_BARRIER> norm;
        if (from.current_state != D3D12_RESOURCE_STATE_COMMON) {
            norm.push_back(transition(input_target.resource, from.current_state,
                                      D3D12_RESOURCE_STATE_COMMON, input_target.subresource));
        }
        if (to.current_state != D3D12_RESOURCE_STATE_COMMON) {
            norm.push_back(transition(output_target.resource, to.current_state,
                                      D3D12_RESOURCE_STATE_COMMON, output_target.subresource));
        }
        const std::array deps{input.pending_copy_for(in_tail), output.pending_copy_for(out_tail)};
        const UINT64 bf = state_->submit_barriers(norm, deps);
        input.record_direct(in_tail, bf);
        output.record_direct(out_tail, bf);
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
    UINT64 df = 0;
    state_->copy_texture_region(input_target.resource, input_target.subresource, region,
                                output_target.resource, output_target.subresource,
                                destination_x, destination_y,
                                {input.pending_copy_for(in_tail), output.pending_copy_for(out_tail)}, &df);
    input.record_direct(in_tail, df);
    output.record_direct(out_tail, df);
    if (destination_x == 0 && destination_y == 0 &&
        region.width == blocks_for(to.width, block) * block &&
        region.height == blocks_for(to.height, block) * block) {
        output.mip_valid[destination_mip] = input.mip_valid[source_mip];
    } else if (!input.mip_valid[source_mip]) {
        output.mip_valid[destination_mip] = 0;
    }
}

void Device::copy_reinterpret(const Texture2D& source, const Texture2D& destination,
                              std::uint32_t source_mip, std::uint32_t destination_mip) const {
    const auto& input = check_texture(source);
    const auto& output = check_texture(destination);
    input.require_resident_mip(source_mip);
    output.require_resident_mip(destination_mip);
    if (input.streams_mips() && !input.mip_valid[source_mip]) {
        throw std::logic_error("Reinterpret copy requires an initialized streaming source mip");
    }
    const auto input_target = input.target_for(source_mip);
    const auto output_target = output.target_for(destination_mip);
    const bool in_tail = input.mip_in_tail(source_mip);
    const bool out_tail = output.mip_in_tail(destination_mip);
    state_->ensure_resident(input_target.vram_id, *input_target.block);
    state_->ensure_resident(output_target.vram_id, *output_target.block);
    if (&input == &output && source_mip == destination_mip) {
        throw std::invalid_argument("Reinterpret copy requires distinct subresources");
    }
    auto& from = input.mips.at(source_mip);
    auto& to = output.mips.at(destination_mip);
    if (from.current_state != D3D12_RESOURCE_STATE_COMMON ||
        to.current_state != D3D12_RESOURCE_STATE_COMMON) {
        std::vector<D3D12_RESOURCE_BARRIER> norm;
        if (from.current_state != D3D12_RESOURCE_STATE_COMMON) {
            norm.push_back(transition(input_target.resource, from.current_state,
                                      D3D12_RESOURCE_STATE_COMMON, input_target.subresource));
        }
        if (to.current_state != D3D12_RESOURCE_STATE_COMMON) {
            norm.push_back(transition(output_target.resource, to.current_state,
                                      D3D12_RESOURCE_STATE_COMMON, output_target.subresource));
        }
        const std::array deps{input.pending_copy_for(in_tail), output.pending_copy_for(out_tail)};
        const UINT64 bf = state_->submit_barriers(norm, deps);
        input.record_direct(in_tail, bf);
        output.record_direct(out_tail, bf);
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
    UINT64 df = 0;
    state_->copy_reinterpret(input_target.resource, input_target.subresource, from.footprint,
                             output_target.resource, output_target.subresource, to.footprint,
                             staging_bytes,
                             {input.pending_copy_for(in_tail), output.pending_copy_for(out_tail)}, &df);
    input.record_direct(in_tail, df);
    output.record_direct(out_tail, df);
    output.mip_valid[destination_mip] = input.mip_valid[source_mip];
}

void Device::clear_depth(const Texture2D& depth_target, float depth) const {
    const auto& target = check_texture(depth_target);
    target.require_resident_mip(0);
    const auto target_location = target.target_for(0);
    const bool in_tail = target.mip_in_tail(0U);
    state_->ensure_resident(target_location.vram_id, *target_location.block);
    if (target.usage != TextureUsage::DepthStencil || target.format != TextureFormat::D32Float) {
        throw std::invalid_argument("clear_depth requires a D32Float DepthStencil texture");
    }
    if (target.mips.front().current_state != D3D12_RESOURCE_STATE_COMMON) {
        const UINT64 bf = state_->submit_barriers(
            {transition(target_location.resource, target.mips.front().current_state,
                        D3D12_RESOURCE_STATE_COMMON, target_location.subresource)},
            std::span<const UINT64>(&target.pending_copy_for(in_tail), 1U));
        target.record_direct(in_tail, bf);
        target.mips.front().current_state = D3D12_RESOURCE_STATE_COMMON;
    }
    UINT64 df = 0;
    state_->clear_depth(target_location.resource, depth, {target.pending_copy_for(in_tail)}, &df);
    target.record_direct(in_tail, df);
    target.mip_valid[0] = 1;
}

void Device::blit(const Texture2D& source, const Texture2D& destination, const BlitOptions& options) const {
    const auto& input = check_texture(source);
    const auto& output = check_texture(destination);
    state_->ensure_resident(input.vram_id, input.block);
    state_->ensure_resident(output.vram_id, output.block);
    if (!is_blit_source_format(input.format) || output.format != TextureFormat::Rgba8Unorm) {
        throw std::invalid_argument("Blit requires a supported color or BCn source and an RGBA8 UNORM destination");
    }
    // An evicted streaming texture is sampled from its resident tail, never from a freed resource.
    UINT source_mip = options.source_mip;
    if (input.mips.size() <= source_mip) {
        throw std::invalid_argument("Blit source mip exceeds the texture mip chain");
    }
    // Only a streaming texture can have genuinely lost mips; for a normal texture the residency
    // controller's first-resident mip is advisory bookkeeping and the data is still intact.
    if (input.streams_mips()) {
        const std::uint32_t first_resident = texture_first_resident_mip(source);
        if (source_mip < first_resident) {
            source_mip = first_resident;
            ++state_->mip_clamped_blit_count;
        }
        if (input.mips.size() <= source_mip) {
            throw std::logic_error("Texture reports a first resident mip outside its chain");
        }
    }
    // A promoted or never-uploaded mip has no defined content; sample the next mip that does
    // instead of silently reading an uninitialized or freed resource.
    if (input.streams_mips() && input.mip_valid[source_mip] == 0U) {
        std::uint32_t next = source_mip;
        while (next < input.mip_valid.size() && input.mip_valid[next] == 0U) {
            ++next;
        }
        if (next == input.mip_valid.size()) {
            throw std::logic_error("Blit has no initialized streaming source mip");
        }
        source_mip = next;
        ++state_->mip_clamped_blit_count;
    }
    auto& from = input.mips[source_mip];
    auto& to = output.mips.front();
    const auto source_location = input.target_for(source_mip);
    BlitOptions blit_options = options;
    blit_options.source_mip = source_location.subresource;
    if (&input == &output || output.usage != TextureUsage::RenderTarget ||
        from.width != to.width || from.height != to.height) {
        throw std::invalid_argument("Blit requires distinct, equally sized textures and a render target destination");
    }
    auto& descriptor_owner = check_texture_mutable(source);
    const auto source_srv = state_->source_srv(descriptor_owner, source_location.resource,
                                               source_location.subresource,
                                               from.footprint.Footprint.Format);
    const bool in_tail = input.mip_in_tail(source_mip);
    const bool out_tail = output.mip_in_tail(0U);
    UINT64 df = 0;
    state_->ensure_resident(source_location.vram_id, *source_location.block);
    state_->blit(source_location.resource, output.texture, source_srv, from.width, from.height,
                 blit_options, nullptr, 0, from.current_state, to.current_state,
                 {input.pending_copy_for(in_tail), output.pending_copy_for(out_tail)}, &df);
    input.record_direct(in_tail, df);
    output.record_direct(out_tail, df);
    output.mip_valid[0] = input.mip_valid[source_mip];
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
    if (input.streams_mips() && !input.mip_valid[0]) {
        throw std::logic_error("Present requires an initialized streaming base mip");
    }
    if (input.format != TextureFormat::Rgba8Unorm || base.width != output.width || base.height != output.height) {
        throw std::invalid_argument("Present requires an RGBA8 UNORM source matching the window surface");
    }

    ComPtr<ID3D12Resource> target;
    const auto index = output.swap_chain->GetCurrentBackBufferIndex();
    check(output.swap_chain->GetBuffer(index, IID_PPV_ARGS(target.GetAddressOf())), "Get current swap-chain buffer");
    input.require_resident_mip(0);
    const auto source_location = input.target_for(0);
    state_->ensure_resident(source_location.vram_id, *source_location.block);
    auto& descriptor_owner = check_texture_mutable(source);
    const auto source_srv = state_->source_srv(descriptor_owner, source_location.resource,
                                               source_location.subresource,
                                               DXGI_FORMAT_R8G8B8A8_UNORM);
    const bool in_tail = input.mip_in_tail(0U);
    UINT64 df = 0;
    const auto status = state_->blit(source_location.resource, target, source_srv, output.width,
                                    output.height, {}, output.swap_chain.Get(), sync_interval,
                                    base.current_state, D3D12_RESOURCE_STATE_COMMON,
                                    {input.pending_copy_for(in_tail)}, &df);
    input.record_direct(in_tail, df);
    base.current_state = D3D12_RESOURCE_STATE_COMMON;
    check(status, "Present D3D12 window surface");
    return status == DXGI_STATUS_OCCLUDED ? PresentStatus::Occluded : PresentStatus::Submitted;
}

std::uint64_t Device::current_fence() const noexcept {
    return state_->current_fence();
}

CopyFenceObservation Device::copy_fence_observation() const noexcept {
    return state_->copy_fence_observation();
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

std::uint64_t Device::bind_buffer_srv(const Buffer& buffer) const {
    const auto& resource = check_range(buffer, 0U, 1U);
    state_->ensure_resident(resource.vram_id, resource.block);
    const auto fence = state_->bind_srv(resource.buffer, resource.current_state,
                                        resource.pending_copy_fence, resource.last_direct_fence);
    resource.pending_copy_fence = 0;
    return fence;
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
    std::vector<UINT64> copy_deps;

    for (const auto& tb : textures) {
        if (!tb.texture) {
            throw std::invalid_argument("Null texture pointer in transition_barriers");
        }
        const auto& tex = check_texture(*tb.texture);
        state_->ensure_resident(tex.vram_id, tex.block);
        if (tex.tail_vram_id != 0ULL) {
            state_->ensure_resident(tex.tail_vram_id, tex.tail_block);
        }
        if (tb.mip == kAllMips) {
            if (tex.head_pending_copy_fence > 0ULL) {
                copy_deps.push_back(tex.head_pending_copy_fence);
            }
            if (tex.tail_pending_copy_fence > 0ULL) {
                copy_deps.push_back(tex.tail_pending_copy_fence);
            }
        } else if (tb.mip < tex.mips.size()) {
            const UINT64 dep = tex.pending_copy_for(tex.mip_in_tail(tb.mip));
            if (dep > 0ULL) {
                copy_deps.push_back(dep);
            }
        }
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
                    // A streaming texture spans two resources, so "all subresources" is one barrier each.
                    if (tex.texture) {
                        barriers.push_back(transition(tex.texture.Get(), first_state, after,
                                                      D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES));
                    }
                    if (tex.tail) {
                        barriers.push_back(transition(tex.tail.Get(), first_state, after,
                                                      D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES));
                    }
                    tex_updates.push_back({&tex, 0U, static_cast<UINT>(tex.mips.size()), after});
                }
            } else {
                for (UINT m = 0; m < tex.mips.size(); ++m) {
                    if (tex.mips[m].current_state != after) {
                        tex.require_resident_mip(m);
                        const auto location = tex.target_for(m);
                        barriers.push_back(transition(location.resource, tex.mips[m].current_state,
                                                      after, location.subresource));
                        tex_updates.push_back({&tex, m, m + 1U, after});
                    }
                }
            }
        } else {
            if (tb.mip >= tex.mips.size()) {
                throw std::out_of_range("Texture barrier mip index out of range");
            }
            tex.require_resident_mip(tb.mip);
            if (tex.mips[tb.mip].current_state != after) {
                const auto location = tex.target_for(tb.mip);
                barriers.push_back(transition(location.resource, tex.mips[tb.mip].current_state,
                                              after, location.subresource));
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
        state_->ensure_resident(buf.vram_id, buf.block);
        if (buf.pending_copy_fence > 0ULL) {
            copy_deps.push_back(buf.pending_copy_fence);
        }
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

    const UINT64 barrier_fence = state_->submit_barriers(barriers, copy_deps);
    if (barrier_fence > 0ULL) {
        for (const auto& tb : textures) {
            const auto& tex = check_texture(*tb.texture);
            if (tb.mip == kAllMips) {
                if (tex.texture) {
                    tex.record_direct(false, barrier_fence);
                }
                if (tex.tail) {
                    tex.record_direct(true, barrier_fence);
                }
            } else {
                tex.record_direct(tex.mip_in_tail(tb.mip), barrier_fence);
            }
        }
        for (const auto& bb : buffers) {
            bb.buffer->resource_->pending_copy_fence = 0;
            bb.buffer->resource_->last_direct_fence =
                std::max(bb.buffer->resource_->last_direct_fence, barrier_fence);
        }
    }
    for (const auto& u : tex_updates) {
        for (UINT m = u.mip_begin; m < u.mip_end; ++m) {
            u.res->mips[m].current_state = u.after;
        }
    }
    for (const auto& u : buf_updates) {
        u.res->current_state = u.after;
    }
}

void Device::advance_frame() const {
    state_->frame_index.fetch_add(1ULL);
}

void Device::set_vram_budget_override(std::uint64_t bytes) const {
    state_->budget_override.store(bytes);
}

std::size_t Device::evict_streaming_mips_for_budget(std::uint64_t target_budget_bytes) const {
    std::uint64_t effective = target_budget_bytes;
    if (effective == 0ULL) {
        effective = state_->budget_override.load();
    }
    if (effective == 0ULL) {
        effective = local_video_memory().budget_bytes;
    }
    if (effective == 0ULL) {
        return 0U;
    }

    struct Candidate {
        std::uint64_t last_used = 0ULL;
        Texture2D::Resource* resource = nullptr;
    };
    std::vector<Candidate> candidates;
    {
        const std::lock_guard lock(state_->vram_mutex);
        candidates.reserve(state_->streaming_resources.size());
        for (auto* resource : state_->streaming_resources) {
            if (resource == nullptr || !resource->head_resident) {
                continue;
            }
            const auto entry = state_->residency.get(resource->vram_id);
            if (entry.has_value() && entry->pinned) {
                continue;
            }
            candidates.push_back(Candidate{entry.has_value() ? entry->last_used_frame : 0ULL, resource});
        }
    }
    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate& a, const Candidate& b) { return a.last_used < b.last_used; });

    // Capacity is not usage: evicting a high-resolution resource only lowers the high-water mark if
    // the comparison counts live allocations, not reserved chunk space.
    const auto used_bytes = [&]() -> std::uint64_t {
        const std::lock_guard lock(state_->vram_mutex);
        state_->reclaim_deferred_blocks_locked();
        const std::uint64_t alloc = state_->suballocator.total_allocated_bytes();
        const std::uint64_t pending_free = state_->pending_deferred_free_bytes_locked();
        std::uint64_t used = alloc > pending_free ? (alloc - pending_free) : 0ULL;
        used += state_->staging_ring ? state_->staging_ring->capacity() : 0ULL;
        for (const auto& [handle, resource] : state_->standalone_pageables) {
            const auto entry = state_->residency.get(handle);
            if (entry.has_value() && entry->resident) {
                used += entry->byte_size;
            }
        }
        return used;
    };

    const std::uint64_t high_water = effective - (effective * 15ULL) / 100ULL;  // 85% of the budget
    std::size_t evicted = 0U;
    for (const auto& candidate : candidates) {
        if (used_bytes() <= high_water) {
            break;
        }
        (void)evict_streaming_head(*candidate.resource);
        ++evicted;
    }
    return evicted;
}

std::size_t Device::trim_vram_to_budget(std::uint64_t target_budget_bytes) const {
    // Mip-level eviction first: it keeps the texture sampleable at its tail, which is cheaper than
    // paging out a whole heap, and only then fall back to the residency controller's heap trim.
    const std::size_t mips = evict_streaming_mips_for_budget(target_budget_bytes);
    return mips + state_->trim_vram_to_budget(target_budget_bytes);
}

std::size_t Device::reclaim_empty_heap_chunks() const {
    const std::lock_guard vlock(state_->vram_mutex);
    state_->reclaim_deferred_blocks_locked();
    return state_->reclaim_empty_chunks_locked();
}

Device::Texture2D::Resource& Device::check_texture_mutable(const Texture2D& texture) const {
    return const_cast<Texture2D::Resource&>(check_texture(texture));
}

std::uint64_t Device::evict_texture_mips(const Texture2D& texture) const {
    auto& tex = check_texture_mutable(texture);
    if (!tex.streams_mips()) {
        throw std::logic_error(
            "evict_texture_mips requires a texture created by create_streaming_texture2d");
    }
    if (!tex.head_resident) {
        throw std::logic_error("The high-resolution mips of this texture are already evicted");
    }
    return evict_streaming_head(tex);
}

std::uint64_t Device::evict_streaming_head(Texture2D::Resource& tex) const {
    const std::uint64_t reclaimed = tex.head_bytes;
    const bool can_track_fences = state_->fence && state_->copy_queue_fence &&
                                  !tex.head_fence_unknown &&
                                  SUCCEEDED(state_->queue_error) &&
                                  SUCCEEDED(state_->copy_error);
    UINT64 direct_dep = can_track_fences ? tex.head_direct_fence : 0ULL;
    UINT64 copy_dep = can_track_fences ? tex.head_copy_fence : 0ULL;

    if (!can_track_fences) {
        // Conservative fallback whenever the resource's last-use fence cannot be established.
        state_->wait_idle();
        state_->wait_copy_idle();
        direct_dep = 0ULL;
        copy_dep = 0ULL;
    } else if (tex.vram_id != 0ULL) {
        // Ensure any still-referenced backing resource stays resident until its fence retires.
        state_->ensure_resident(tex.vram_id, tex.block);
    }

    ComPtr<ID3D12Resource> old_head = std::move(tex.texture);
    const SuballocationBlock old_block = tex.block;
    const std::uint64_t old_vram_id = tex.vram_id;

    // Immediately switch subsequent draws to the resident tail while retaining `old_head` and its
    // placed block until both DIRECT and COPY fences complete.
    tex.vram_id = 0ULL;
    tex.block = {};
    tex.head_bytes = 0ULL;
    tex.head_resident = false;
    ++tex.descriptor_epoch;
    tex.head_direct_fence = 0ULL;
    tex.head_copy_fence = 0ULL;
    tex.head_pending_copy_fence = 0ULL;
    tex.head_fence_unknown = false;
    state_->residency.set_first_resident_mip(tex.tail_vram_id, 0U);
    for (UINT m = 0; m < tex.head_mips; ++m) {
        tex.mips[m].current_state = D3D12_RESOURCE_STATE_COMMON;
        tex.mip_valid[m] = 0U;
    }
    if (old_vram_id != 0ULL) {
        state_->release_vram_allocation(old_vram_id, old_block, direct_dep, copy_dep,
                                        std::move(old_head));
    }
    state_->mip_reclaimed_bytes.fetch_add(reclaimed);
    state_->streaming_evicted_count.fetch_add(1ULL);
    return reclaimed;
}

std::uint64_t Device::stream_texture_mips(const Texture2D& texture,
                                          std::span<const TextureMipUpload> mips) const {
    auto& tex = check_texture_mutable(texture);
    if (mips.empty()) {
        return 0ULL;
    }
    // Preflight the entire request before any side effect: no promotion, barrier or submission
    // happens for input that does not fully validate.
    std::vector<bool> seen(tex.mips.size(), false);
    bool needs_head = false;
    std::uint64_t bytes = 0ULL;
    bool touches_head = false;
    bool touches_tail = false;
    for (const auto& upload : mips) {
        if (upload.mip >= tex.mips.size()) {
            throw std::out_of_range("Streaming mip index exceeds the texture mip chain");
        }
        if (seen[upload.mip]) {
            throw std::invalid_argument("A streaming batch must not repeat a mip");
        }
        seen[upload.mip] = true;
        const auto& layout = tex.mips[upload.mip];
        if (upload.pixels.size() != layout.rows * layout.row_bytes) {
            throw std::invalid_argument(
                "A streamed mip must be tightly packed at the mip's dimensions and format");
        }
        const bool in_tail = tex.mip_in_tail(upload.mip);
        touches_head = touches_head || !in_tail;
        touches_tail = touches_tail || in_tail;
        needs_head = needs_head || !in_tail;
        bytes += static_cast<std::uint64_t>(upload.pixels.size());
    }
    // A tail-only batch never touches the high-resolution resource, so it never promotes it.
    if (needs_head && tex.streams_mips() && !tex.head_resident) {
        (void)promote_texture_mips(texture);
    }

    struct Slice {
        UINT mip;
        std::size_t offset;
        std::size_t size;
        const std::byte* source;
    };
    std::vector<Slice> slices;
    slices.reserve(mips.size());
    std::vector<D3D12_RESOURCE_BARRIER> transitions;
    std::vector<ComPtr<ID3D12Resource>> targets;
    targets.reserve(mips.size());
    std::size_t staging_bytes = 0U;
    constexpr std::size_t placement = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
    for (const auto& upload : mips) {
        auto& layout = tex.mips[upload.mip];
        const auto target = tex.target_for(upload.mip);
        state_->ensure_resident(target.vram_id, *target.block);
        staging_bytes = (staging_bytes + placement - 1U) & ~(placement - 1U);
        slices.push_back(Slice{upload.mip, staging_bytes, layout.staging_bytes,
                               upload.pixels.data()});
        staging_bytes += layout.staging_bytes;
        if (layout.current_state != D3D12_RESOURCE_STATE_COMMON) {
            transitions.push_back(transition(target.resource, layout.current_state,
                                             D3D12_RESOURCE_STATE_COMMON, target.subresource));
        }
        targets.emplace_back(target.resource);
    }
    if (!transitions.empty()) {
        std::vector<UINT64> deps;
        if (touches_head && tex.head_pending_copy_fence > 0ULL) {
            deps.push_back(tex.head_pending_copy_fence);
        }
        if (touches_tail && tex.tail_pending_copy_fence > 0ULL) {
            deps.push_back(tex.tail_pending_copy_fence);
        }
        const UINT64 barrier_fence = state_->submit_barriers(transitions, deps);
        if (touches_head) {
            tex.record_direct(false, barrier_fence);
        }
        if (touches_tail) {
            tex.record_direct(true, barrier_fence);
        }
        for (const auto& slice : slices) {
            tex.mips[slice.mip].current_state = D3D12_RESOURCE_STATE_COMMON;
        }
    }
    const UINT64 direct_dep = std::max(touches_head ? tex.head_direct_fence : 0ULL,
                                       touches_tail ? tex.tail_direct_fence : 0ULL);
    // One submission for the whole validated batch instead of one per mip.
    const UINT64 fence = state_->submit_async_copy_batch(
        targets, direct_dep, staging_bytes, D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT, false,
        [&](std::byte* mapped) {
            for (const auto& slice : slices) {
                const auto& layout = tex.mips[slice.mip];
                auto* rows =
                    mapped + slice.offset + static_cast<std::size_t>(layout.footprint.Offset);
                const std::size_t pitch = layout.footprint.Footprint.RowPitch;
                for (UINT row = 0; row < layout.rows; ++row) {
                    std::memcpy(rows + row * pitch, slice.source + row * layout.row_bytes,
                                layout.row_bytes);
                }
            }
        },
        [&](ID3D12GraphicsCommandList* list, ID3D12Resource* staging, std::size_t staging_offset) {
            for (const auto& slice : slices) {
                const auto& layout = tex.mips[slice.mip];
                const auto target = tex.target_for(slice.mip);
                D3D12_TEXTURE_COPY_LOCATION image{};
                image.pResource = target.resource;
                image.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
                image.SubresourceIndex = target.subresource;
                D3D12_TEXTURE_COPY_LOCATION linear{};
                linear.pResource = staging;
                linear.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
                linear.PlacedFootprint = layout.footprint;
                linear.PlacedFootprint.Offset =
                    slice.offset + layout.footprint.Offset + staging_offset;
                list->CopyTextureRegion(&image, 0, 0, 0, &linear, nullptr);
            }
        });
    if (touches_head) {
        tex.record_copy(false, fence, false);
    }
    if (touches_tail) {
        tex.record_copy(true, fence, false);
    }
    for (const auto& upload : mips) {
        tex.mip_valid[upload.mip] = 1U;
    }
    state_->streamed_mip_count.fetch_add(mips.size());
    state_->streamed_bytes.fetch_add(bytes);
    return fence;
}

void Device::wait_copy_fence(std::uint64_t value) const {
    state_->wait_copy_fence(value);
}

std::uint64_t Device::promote_texture_mips(const Texture2D& texture) const {
    auto& tex = check_texture_mutable(texture);
    if (!tex.streams_mips()) {
        throw std::logic_error(
            "promote_texture_mips requires a texture created by create_streaming_texture2d");
    }
    if (tex.head_resident) {
        throw std::logic_error("The high-resolution mips of this texture are already resident");
    }
    D3D12_RESOURCE_DESC head_desc = tex.desc;
    head_desc.MipLevels = static_cast<UINT16>(tex.head_mips);
    std::uint64_t bytes = 0;
    tex.texture = state_->allocate_managed(
        head_desc, HeapKind::NonRtDsTextures, D3D12_RESOURCE_STATE_COMMON, nullptr, tex.head_mips,
        tex.block, tex.vram_id, bytes);
    state_->residency.set_pinned(tex.vram_id, tex.pinned);
    tex.head_bytes = bytes;
    tex.head_resident = true;
    ++tex.descriptor_epoch;
    tex.head_direct_fence = 0ULL;
    tex.head_copy_fence = 0ULL;
    tex.head_pending_copy_fence = 0ULL;
    tex.head_fence_unknown = false;
    for (UINT m = 0; m < tex.head_mips; ++m) {
        tex.mips[m].current_state = D3D12_RESOURCE_STATE_COMMON;
        tex.mip_valid[m] = 0U;
    }
    state_->mip_promotion_count.fetch_add(1ULL);
    state_->streaming_evicted_count.fetch_sub(1ULL);
    return bytes;
}

void Device::touch_resource(const Texture2D& texture) const {
    const auto& tex = check_texture(texture);
    state_->ensure_resident(tex.vram_id, tex.block);
    if (tex.tail_vram_id != 0ULL) {
        state_->ensure_resident(tex.tail_vram_id, tex.tail_block);
    }
}

void Device::touch_resource(const Buffer& buffer) const {
    if (!buffer.resource_ || buffer.resource_->owner != state_) {
        throw std::invalid_argument("Buffer does not belong to this RHI device");
    }
    state_->ensure_resident(buffer.resource_->vram_id, buffer.resource_->block);
}

void Device::set_texture_pinned(const Texture2D& texture, bool pinned) const {
    auto& tex = check_texture_mutable(texture);
    tex.pinned = pinned;
    state_->residency.set_pinned(tex.vram_id, pinned);
    if (tex.tail_vram_id != 0ULL) {
        state_->residency.set_pinned(tex.tail_vram_id, pinned);
    }
}

void Device::set_buffer_pinned(const Buffer& buffer, bool pinned) const {
    if (!buffer.resource_ || buffer.resource_->owner != state_) {
        throw std::invalid_argument("Buffer does not belong to this RHI device");
    }
    state_->residency.set_pinned(buffer.resource_->vram_id, pinned);
}

bool Device::is_buffer_resident(const Buffer& buffer) const {
    if (!buffer.resource_ || buffer.resource_->owner != state_) {
        throw std::invalid_argument("Buffer does not belong to this RHI device");
    }
    const auto entry = state_->residency.get(buffer.resource_->vram_id);
    return !entry.has_value() || entry->resident;
}

void Device::set_texture_first_resident_mip(const Texture2D& texture, std::uint32_t mip) const {
    const auto& tex = check_texture(texture);
    if (mip >= tex.mips.size()) {
        throw std::out_of_range("First resident mip index exceeds texture mip levels");
    }
    if (tex.streams_mips()) {
        if (mip >= tex.head_mips) {
            // Real demotion: the high-resolution resource leaves VRAM, the tail keeps sampling.
            if (tex.head_resident) {
                (void)evict_texture_mips(texture);
            }
            state_->residency.set_first_resident_mip(tex.tail_vram_id, mip - tex.head_mips);
            return;
        }
        if (!tex.head_resident) {
            throw std::logic_error(
                "Evicted high-resolution mips need promote_texture_mips and a re-upload");
        }
        state_->residency.set_first_resident_mip(tex.vram_id, mip);
        return;
    }
    state_->residency.set_first_resident_mip(tex.vram_id, mip);
}

std::uint32_t Device::texture_first_resident_mip(const Texture2D& texture) const {
    const auto& tex = check_texture(texture);
    if (tex.streams_mips()) {
        if (tex.head_resident) {
            return 0U;
        }
        const auto tail_entry = state_->residency.get(tex.tail_vram_id);
        return tex.head_mips + (tail_entry.has_value() ? tail_entry->first_resident_mip : 0U);
    }
    const auto entry = state_->residency.get(tex.vram_id);
    return entry.has_value() ? entry->first_resident_mip : 0U;
}

bool Device::is_texture_resident(const Texture2D& texture) const {
    const auto& tex = check_texture(texture);
    if (tex.streams_mips()) {
        return tex.head_resident;
    }
    const auto entry = state_->residency.get(tex.vram_id);
    return !entry.has_value() || entry->resident;
}

MemoryStats Device::memory_stats() const {
    const auto local = local_video_memory();
    const std::lock_guard vlock(state_->vram_mutex);
    const std::lock_guard clock(state_->copy_mutex);
    if (state_->copy_queue_fence && state_->staging_ring) {
        state_->staging_ring->retire(state_->copy_queue_fence->GetCompletedValue());
    }
    state_->reclaim_deferred_blocks_locked();
    // The persistent UPLOAD staging ring is local video memory too; DXGI already counts it, but a
    // WARP or freshly created device may not report it yet, so never report less than we hold.
    const std::uint64_t ring_bytes = state_->staging_ring ? state_->staging_ring->capacity() : 0ULL;
    MemoryStats stats;
    stats.local_budget_bytes = state_->budget_override.load() > 0ULL ? state_->budget_override.load() : local.budget_bytes;
    stats.local_usage_bytes =
        std::max(local.usage_bytes, state_->total_tracked_resident_bytes_locked() + ring_bytes);
    if (state_->staging_ring) {
        stats.staging_ring_capacity_bytes = state_->staging_ring->capacity();
        stats.staging_ring_used_bytes = state_->staging_ring->used_bytes();
        stats.staging_ring_reused_allocations = state_->staging_ring->reused_allocations();
    }
    stats.staging_fallback_allocations = state_->staging_fallback_allocations.load();
    stats.copy_queue_submissions = state_->copy_queue_submissions.load();
    stats.direct_queue_wait_on_copy_count = state_->direct_queue_wait_on_copy_count.load();
    stats.copy_queue_wait_on_direct_count = state_->copy_queue_wait_on_direct_count.load();
    stats.heap_chunk_count = state_->suballocator.chunk_count();
    stats.heap_allocated_bytes = state_->suballocator.total_allocated_bytes();
    stats.heap_capacity_bytes = state_->suballocator.total_chunk_bytes();
    stats.heap_free_bytes = state_->suballocator.total_free_bytes();
    stats.heap_largest_free_block_bytes = state_->suballocator.largest_free_block_bytes();
    stats.empty_heap_chunk_count = state_->suballocator.empty_chunk_count();
    stats.heap_reclaimed_bytes = state_->suballocator.total_reclaimed_bytes();
    stats.heap_reclaimed_chunk_count = state_->suballocator.reclaimed_chunk_count();
    stats.heap_pending_reclaim_chunk_count = state_->suballocator.pending_reclaim_chunk_count();
    stats.heap_size_classes = state_->suballocator.size_class_stats();
    stats.placed_resource_count = state_->suballocator.live_allocation_count();
    stats.resident_resource_count = state_->residency.resident_count();
    stats.evicted_resource_count = state_->residency.evicted_count();
    stats.mip_clamped_texture_count = state_->residency.mip_clamped_count();
    stats.mip_streaming_texture_count = state_->streaming_texture_count.load();
    stats.mip_evicted_texture_count = state_->streaming_evicted_count.load();
    stats.mip_reclaimed_bytes = state_->mip_reclaimed_bytes.load();
    stats.mip_promotion_count = state_->mip_promotion_count.load();
    stats.mip_clamped_blit_count = state_->mip_clamped_blit_count.load();
    stats.streamed_mip_count = state_->streamed_mip_count.load();
    stats.streamed_bytes = state_->streamed_bytes.load();
    stats.eviction_count = state_->eviction_count.load();
    stats.promotion_count = state_->promotion_count.load();
    stats.direct_committed_allocations = state_->direct_committed_allocations.load();
    if (state_->descriptor_pool) {
        stats.descriptor_pool_capacity = state_->descriptor_pool->capacity();
        stats.descriptor_pool_live = state_->descriptor_pool->live_count();
        stats.descriptor_pool_peak = state_->descriptor_pool->peak_live_count();
        stats.descriptor_pool_pages = state_->descriptor_pool->page_count();
        stats.descriptor_pool_reuses = state_->descriptor_pool->reuse_count();
    }
    stats.descriptor_updates = state_->descriptor_updates.load();
    stats.descriptor_reuses = state_->descriptor_reuses.load();
    stats.descriptor_releases = state_->descriptor_releases.load();
    PROCESS_MEMORY_COUNTERS_EX process{};
    process.cb = sizeof(process);
    if (GetProcessMemoryInfo(GetCurrentProcess(),
                             reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&process),
                             sizeof(process))) {
        stats.process_private_bytes = process.PrivateUsage;
        stats.process_working_set_bytes = process.WorkingSetSize;
    }
    ComPtr<IDXGIAdapter3> adapter3;
    if (SUCCEEDED(state_->dxgi_adapter.As(&adapter3))) {
        DXGI_QUERY_VIDEO_MEMORY_INFO nonlocal{};
        if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL,
                                                    &nonlocal))) {
            stats.nonlocal_budget_bytes = nonlocal.Budget;
            stats.nonlocal_usage_bytes = nonlocal.CurrentUsage;
        }
    }
    return stats;
}

PerformanceSnapshot Device::performance_snapshot() const {
    const auto stats = memory_stats();
    const auto now = std::chrono::steady_clock::now();
    const std::uint64_t frame = state_->frame_index.load();
    const std::uint64_t copies = stats.copy_queue_submissions;
    const std::uint64_t uploaded = state_->uploaded_bytes.load();
    const std::uint64_t streamed = state_->streamed_bytes.load();
    const std::uint64_t evictions = stats.eviction_count;
    const std::uint64_t promotions = stats.promotion_count;

    PerformanceSnapshot out;
    out.frame_index = frame;
    out.heap_allocated_bytes = stats.heap_allocated_bytes;
    out.local_usage_bytes = stats.local_usage_bytes;
    out.local_budget_bytes = stats.local_budget_bytes;

    const std::lock_guard lock(state_->perf_mutex);
    auto& baseline = state_->perf_baseline;
    if (!baseline.valid) {
        baseline = State::PerformanceBaseline{true, frame, copies, uploaded, streamed, evictions,
                                             promotions, now};
        return out;
    }
    out.frames_since_previous = frame - baseline.frame_index;
    out.copy_submissions_since_previous = copies - baseline.copy_submissions;
    out.uploaded_bytes_since_previous = uploaded - baseline.uploaded_bytes;
    out.streamed_bytes_since_previous = streamed - baseline.streamed_bytes;
    out.evictions_since_previous = evictions - baseline.evictions;
    out.promotions_since_previous = promotions - baseline.promotions;
    const double seconds = std::chrono::duration<double>(now - baseline.time).count();
    out.elapsed_seconds_since_previous = seconds;
    if (seconds > 0.0 && out.frames_since_previous > 0ULL) {
        out.frames_per_second = static_cast<double>(out.frames_since_previous) / seconds;
    }
    baseline = State::PerformanceBaseline{true, frame, copies, uploaded, streamed, evictions,
                                         promotions, now};
    return out;
}

void Device::reset_performance_baseline() const {
    const std::lock_guard lock(state_->perf_mutex);
    state_->perf_baseline.valid = false;
}

void Device::wait_idle() const {
    state_->wait_idle();
}

} // namespace project6::rhi

#include "project6/d3d12_root_signature.hpp"
#include "d3d12_descriptor_slots.hpp"

#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <stdexcept>

namespace {

using Microsoft::WRL::ComPtr;
using project6::rhi::DescriptorKind;
using project6::rhi::DescriptorTable;
using project6::rhi::DescriptorTableRange;
using project6::rhi::detail::D3D12DescriptorSlots;
using project6::rhi::serialize_d3d12_descriptor_tables;

constexpr UINT texture_width = 4;
constexpr UINT texture_height = 3;
constexpr UINT output_width = 6;
constexpr UINT output_height = 4;
constexpr UINT pixel_bytes = 4;
constexpr UINT output_pixels = output_width * output_height;
constexpr UINT output_bytes = output_pixels * pixel_bytes;
constexpr UINT descriptor_slots = 2;
constexpr UINT dispatch_count = 4;
constexpr UINT srv_offset = 0;
constexpr UINT uav_offset = 2;
constexpr UINT sampler_offset = 1;
constexpr auto queue_type = D3D12_COMMAND_LIST_TYPE_COMPUTE;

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

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template<typename Error, typename Operation>
void rejects(Operation operation, const char* message) {
    try {
        operation();
    } catch (const Error&) {
        return;
    }
    throw std::runtime_error(message);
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

class DispatchQueue {
public:
    explicit DispatchQueue(ID3D12Device& device) : device_(device) {
        if (!event_) {
            check(HRESULT_FROM_WIN32(GetLastError()), "Create dispatch fence event");
        }
        const D3D12_COMMAND_QUEUE_DESC desc{queue_type};
        check(device_.CreateCommandQueue(&desc, IID_PPV_ARGS(queue_.GetAddressOf())), "Create compute queue");
        check(device_.CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence_.GetAddressOf())),
              "Create dispatch fence");
    }

    ~DispatchQueue() { wait(last_submitted_); }

    void submit(ID3D12CommandList& commands, UINT64 fence) {
        ID3D12CommandList* lists[]{&commands};
        queue_->ExecuteCommandLists(1, lists);
        const auto status = queue_->Signal(fence_.Get(), fence);
        if (FAILED(status)) {
            fail_pending("Signal dispatch fence", status);
        }
        last_submitted_ = fence;
    }

    void wait(UINT64 requested) const {
        if (requested == 0 || completed() >= requested) {
            return;
        }
        const auto status = fence_->SetEventOnCompletion(requested, event_.get());
        if (FAILED(status)) {
            fail_pending("Register dispatch fence event", status);
        }
        const auto wait_result = WaitForSingleObject(event_.get(), 20000);
        if (wait_result != WAIT_OBJECT_0) {
            fail_pending("Wait for dispatch fence", HRESULT_FROM_WIN32(
                wait_result == WAIT_FAILED ? GetLastError() : wait_result));
        }
        if (completed() < requested) {
            fail_pending("Verify dispatch fence", E_FAIL);
        }
    }

private:
    [[nodiscard]] UINT64 completed() const {
        const auto value = fence_->GetCompletedValue();
        if (value == (std::numeric_limits<UINT64>::max)()) {
            fail_pending("Read dispatch fence", DXGI_ERROR_DEVICE_REMOVED);
        }
        return value;
    }

    [[noreturn]] void fail_pending(const char* operation, HRESULT status) const {
        std::cerr << operation << " failed (HRESULT 0x" << std::hex << static_cast<UINT>(status)
                  << ", device HRESULT 0x" << static_cast<UINT>(device_.GetDeviceRemovedReason()) << ")\n"
                  << std::flush;
        // Leave submitted resources alive until the test process is torn down.
        std::quick_exit(EXIT_FAILURE);
    }

    ID3D12Device& device_;
    ComPtr<ID3D12CommandQueue> queue_;
    ComPtr<ID3D12Fence> fence_;
    const std::unique_ptr<void, decltype(&CloseHandle)> event_{CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle};
    UINT64 last_submitted_ = 0;
};

using InputPixels = std::array<UINT8, texture_width * texture_height * pixel_bytes>;

InputPixels input_pixels(UINT seed) {
    InputPixels pixels{};
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        pixels[i] = static_cast<UINT8>((i * 53 + seed) % 256);
    }
    return pixels;
}

void verify_readback(ID3D12Resource& readback, const InputPixels& pixels, bool wrap_x, UINT64 fence) {
    std::array<UINT8, output_bytes> result{};
    const D3D12_RANGE bytes_read{0, result.size()};
    const D3D12_RANGE no_write{0, 0};
    void* mapped{};
    check(readback.Map(0, &bytes_read, &mapped), "Map descriptor dispatch readback");
    std::memcpy(result.data(), mapped, result.size());
    readback.Unmap(0, &no_write);

    for (UINT y = 0; y < output_height; ++y) {
        for (UINT x = 0; x < output_width; ++x) {
            const UINT sample_x = wrap_x ? (x + texture_width - 1) % texture_width
                                         : (x == 0 ? 0 : (std::min)(x - 1, texture_width - 1));
            const UINT clamped_y = y == 0 ? 0 : y - 1;
            const UINT input = (clamped_y * texture_width + sample_x) * pixel_bytes;
            const UINT output = (y * output_width + x) * pixel_bytes;
            if (std::memcmp(result.data() + output, pixels.data() + input, pixel_bytes) != 0) {
                std::ostringstream message;
                message << "Descriptor dispatch " << fence << " RGBA mismatch at (" << x << ", " << y << ')';
                throw std::runtime_error(message.str());
            }
        }
    }
}

struct DispatchWork {
    InputPixels pixels;
    bool wrap_x = false;
    ComPtr<ID3D12Resource> upload;
    ComPtr<ID3D12Resource> readback;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commands;
};

void record_dispatch(ID3D12Device& device, ID3D12RootSignature& root, ID3D12PipelineState& pipeline,
                     D3D12DescriptorSlots& slots, DispatchWork& work, UINT64 fence) {
    const auto slot = slots.next_slot();

    D3D12_RESOURCE_DESC texture_desc{};
    texture_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texture_desc.Width = texture_width;
    texture_desc.Height = texture_height;
    texture_desc.DepthOrArraySize = texture_desc.MipLevels = 1;
    texture_desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texture_desc.SampleDesc.Count = 1;
    const auto image = create_resource(device, texture_desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COPY_DEST);
    const auto result = create_resource(device, buffer_desc(output_bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS),
                                        D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    work.readback = create_resource(device, buffer_desc(output_bytes),
                                    D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);

    D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
    UINT64 upload_size{};
    device.GetCopyableFootprints(&texture_desc, 0, 1, 0, &layout, nullptr, nullptr, &upload_size);
    work.upload = create_resource(device, buffer_desc(upload_size),
                                  D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    const D3D12_RANGE no_read{0, 0};
    const D3D12_RANGE upload_written{static_cast<SIZE_T>(layout.Offset), static_cast<SIZE_T>(upload_size)};
    void* mapped{};
    check(work.upload->Map(0, &no_read, &mapped), "Map dispatch texture upload");
    for (UINT row = 0; row < texture_height; ++row) {
        constexpr UINT row_size = texture_width * pixel_bytes;
        auto* destination = static_cast<UINT8*>(mapped) + layout.Offset + row * layout.Footprint.RowPitch;
        std::memcpy(destination, work.pixels.data() + row * row_size, row_size);
    }
    work.upload->Unmap(0, &upload_written);

    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Format = texture_desc.Format;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Texture2D.MipLevels = 1;
    device.CreateShaderResourceView(image.Get(), &srv, slots.resource_cpu(slot, srv_offset));
    D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
    uav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    uav.Buffer.NumElements = output_pixels;
    uav.Buffer.StructureByteStride = pixel_bytes;
    device.CreateUnorderedAccessView(result.Get(), nullptr, &uav, slots.resource_cpu(slot, uav_offset));
    D3D12_SAMPLER_DESC sampler{};
    sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_POINT;
    sampler.AddressU = work.wrap_x ? D3D12_TEXTURE_ADDRESS_MODE_WRAP : D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
    sampler.MaxAnisotropy = 1;
    sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    sampler.MaxLOD = D3D12_FLOAT32_MAX;
    device.CreateSampler(&sampler, slots.sampler_cpu(slot, sampler_offset));

    check(device.CreateCommandAllocator(queue_type, IID_PPV_ARGS(work.allocator.GetAddressOf())),
          "Create compute command allocator");
    check(device.CreateCommandList(0, queue_type, work.allocator.Get(), &pipeline,
              IID_PPV_ARGS(work.commands.GetAddressOf())), "Create compute command list");
    auto* commands = work.commands.Get();

    D3D12_TEXTURE_COPY_LOCATION source{work.upload.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    source.PlacedFootprint = layout;
    const D3D12_TEXTURE_COPY_LOCATION target{image.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    commands->CopyTextureRegion(&target, 0, 0, 0, &source, nullptr);
    const auto before = transition(image.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    commands->ResourceBarrier(1, &before);
    ID3D12DescriptorHeap* heaps[]{slots.resource_heap(), slots.sampler_heap()};
    commands->SetDescriptorHeaps(2, heaps);
    commands->SetComputeRootSignature(&root);
    commands->SetComputeRootDescriptorTable(0, slots.resource_gpu(slot));
    commands->SetComputeRootDescriptorTable(1, slots.sampler_gpu(slot));
    commands->Dispatch(1, 1, 1);
    const auto after = transition(result.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    commands->ResourceBarrier(1, &after);
    commands->CopyBufferRegion(work.readback.Get(), 0, result.Get(), 0, output_bytes);
    check(commands->Close(), "Close descriptor dispatch command list");
    const std::array retained{image.Get(), result.Get()};
    // Only the slot retains these two resources when the caller submits.
    slots.commit(fence, retained);
}

void verify() {
    const auto device = create_warp_device();
    constexpr std::array resources{
        DescriptorTableRange{DescriptorKind::UnorderedAccess, 1, 4, 3, uav_offset},
        DescriptorTableRange{DescriptorKind::ShaderResource, 1, 3, 2, srv_offset},
    };
    constexpr std::array samplers{DescriptorTableRange{DescriptorKind::Sampler, 1, 2, 5, sampler_offset}};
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

    const D3D12DescriptorSlots sampler_only(*device.Get(), 1, 0, 1);
    require(sampler_only.resource_heap() == nullptr && sampler_only.sampler_heap() != nullptr,
            "Sampler-only slots created an unused resource heap");
    rejects<std::out_of_range>([&] { (void)sampler_only.resource_gpu(0); }, "Accepted a handle from an absent heap");

    std::array<DispatchWork, dispatch_count> works{};
    D3D12DescriptorSlots slots(*device.Get(), descriptor_slots, uav_offset + 1, sampler_offset + 1);
    // Destruction drains the queue before releasing submitted work and slots.
    DispatchQueue queue(*device.Get());
    rejects<std::out_of_range>([&] { (void)slots.resource_cpu(0, uav_offset + 1); },
                               "Accepted an invalid descriptor offset");
    rejects<std::out_of_range>([&] { (void)slots.slot_fence(descriptor_slots); }, "Accepted an invalid slot index");

    for (UINT i = 0; i < dispatch_count; ++i) {
        const UINT64 fence = static_cast<UINT64>(i) + 1;
        const auto wanted_slot = i % descriptor_slots;
        if (i >= descriptor_slots) {
            const auto reuse_fence = fence - descriptor_slots;
            require(slots.next_fence() == reuse_fence && slots.slot_fence(wanted_slot) == reuse_fence,
                    "Descriptor slots lost the fence of the next round-robin slot");
            rejects<std::logic_error>([&] { (void)slots.next_slot(); }, "Reused an in-flight descriptor slot");
            rejects<std::logic_error>([&] { slots.commit(fence, {}); }, "Committed an in-flight descriptor slot");
            queue.wait(reuse_fence);
            slots.retire(reuse_fence);
            require(slots.slot_fence((wanted_slot + 1) % descriptor_slots) == reuse_fence + 1,
                    "Retired a later descriptor slot with an earlier completion fence");
        }
        require(slots.next_slot() == wanted_slot && slots.next_fence() == 0, "Descriptor slots did not cycle in order");

        auto& work = works[i];
        work.pixels = input_pixels(i * 57 + 7);
        work.wrap_x = i < descriptor_slots;
        record_dispatch(*device.Get(), *root.Get(), *pipeline.Get(), slots, work, fence);
        queue.submit(*work.commands.Get(), fence);
    }

    queue.wait(dispatch_count);
    slots.retire(dispatch_count);
    require(slots.slot_fence(0) == 0 && slots.slot_fence(1) == 0, "Completed descriptor slots remain busy");
    rejects<std::invalid_argument>([&] { slots.retire(dispatch_count - 1); }, "Accepted a decreasing completion fence");
    rejects<std::invalid_argument>([&] { slots.retire((std::numeric_limits<UINT64>::max)()); },
                                   "Treated device removal as fence completion");
    rejects<std::invalid_argument>([&] { slots.commit(dispatch_count, {}); }, "Reused a completed submission fence");

    for (UINT i = 0; i < dispatch_count; ++i) {
        const auto& work = works[i];
        verify_readback(*work.readback.Get(), work.pixels, work.wrap_x, static_cast<UINT64>(i) + 1);
    }
}

} // namespace

int main() {
    try {
        verify();
        std::cout << "Verified all " << output_bytes * dispatch_count << " GPU output bytes through "
                  << descriptor_slots << " fence-retired WARP SRV, UAV and sampler slots\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

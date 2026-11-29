#include "project6/rhi.hpp"

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace project6::rhi {

namespace {

using Microsoft::WRL::ComPtr;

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

} // namespace

struct Device::State {
    std::wstring name;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commands;
    ComPtr<ID3D12Fence> fence;
    FenceEvent event;
    std::mutex transfer_mutex;
    UINT64 sequence = 0;
    // Keep both resources alive until completion, including on a failed wait.
    ComPtr<ID3D12Resource> pending_resource;
    ComPtr<ID3D12Resource> pending_staging;

    explicit State(Adapter kind) {
        const auto adapter = select_adapter(kind);
        DXGI_ADAPTER_DESC1 desc{};
        check(adapter->GetDesc1(&desc), "GetDesc1");
        name = desc.Description;
        check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(device.GetAddressOf())),
              "D3D12CreateDevice");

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
    }

    ComPtr<ID3D12Resource> allocate(
        const D3D12_RESOURCE_DESC& desc, D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES state) const {
        D3D12_HEAP_PROPERTIES heap{};
        heap.Type = type;
        heap.CreationNodeMask = 1;
        heap.VisibleNodeMask = 1;
        ComPtr<ID3D12Resource> resource;
        check(device->CreateCommittedResource(
                  &heap, D3D12_HEAP_FLAG_NONE, &desc, state, nullptr, IID_PPV_ARGS(resource.GetAddressOf())),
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

    template <typename Record>
    void submit_copy(const ComPtr<ID3D12Resource>& resource, const ComPtr<ID3D12Resource>& staging,
                     D3D12_RESOURCE_STATES copy_state, Record record) {
        const std::lock_guard lock(transfer_mutex);
        if (pending_resource) {
            throw std::runtime_error("D3D12 transfer queue has a submission without confirmed completion");
        }
        if (sequence == std::numeric_limits<UINT64>::max() - 1) {
            throw std::overflow_error("D3D12 transfer fence value exhausted");
        }

        check(allocator->Reset(), "Reset command allocator");
        check(commands->Reset(allocator.Get(), nullptr), "Reset command list");
        D3D12_RESOURCE_BARRIER transition{};
        transition.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        transition.Transition = {resource.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                 D3D12_RESOURCE_STATE_COMMON, copy_state};
        commands->ResourceBarrier(1, &transition);
        record(commands.Get());
        std::swap(transition.Transition.StateBefore, transition.Transition.StateAfter);
        commands->ResourceBarrier(1, &transition);
        check(commands->Close(), "Close transfer command list");

        const auto complete = sequence + 1;
        check(fence->SetEventOnCompletion(complete, event.handle), "SetEventOnCompletion");
        pending_resource = resource;
        pending_staging = staging;
        ID3D12CommandList* lists[] = {commands.Get()};
        queue->ExecuteCommandLists(1, lists);
        check(queue->Signal(fence.Get(), complete), "Signal transfer fence");
        if (WaitForSingleObject(event.handle, INFINITE) != WAIT_OBJECT_0) {
            throw std::runtime_error("Waiting for the D3D12 transfer fence failed");
        }
        check(device->GetDeviceRemovedReason(), "D3D12 transfer device status");
        sequence = complete;
        pending_staging.Reset();
        pending_resource.Reset();
    }

    void copy_texture(const ComPtr<ID3D12Resource>& texture, const ComPtr<ID3D12Resource>& staging,
                      const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint, D3D12_RESOURCE_STATES copy_state) {
        D3D12_TEXTURE_COPY_LOCATION image{};
        image.pResource = texture.Get();
        image.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        image.SubresourceIndex = 0;
        D3D12_TEXTURE_COPY_LOCATION linear{};
        linear.pResource = staging.Get();
        linear.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        linear.PlacedFootprint = footprint;
        const bool upload = copy_state == D3D12_RESOURCE_STATE_COPY_DEST;
        submit_copy(texture, staging, copy_state, [&](ID3D12GraphicsCommandList* list) {
            list->CopyTextureRegion(upload ? &image : &linear, 0, 0, 0, upload ? &linear : &image, nullptr);
        });
    }
};

struct Device::Buffer::Resource {
    std::shared_ptr<State> owner;
    ComPtr<ID3D12Resource> buffer;
    std::size_t size;
};

struct Device::Texture2D::Resource {
    std::shared_ptr<State> owner;
    ComPtr<ID3D12Resource> texture;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT rows{};
    std::size_t row_bytes{};
    std::size_t staging_bytes{};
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

Device::Device(Adapter adapter) : state_(std::make_shared<State>(adapter)) {}
Device::~Device() = default;

std::wstring Device::adapter_name() const {
    return state_->name;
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

Device::Texture2D Device::create_rgba8_texture(std::uint32_t width, std::uint32_t height) const {
    constexpr auto max_dimension = D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION;
    if (width == 0 || height == 0 || width > max_dimension || height > max_dimension) {
        throw std::invalid_argument("RGBA8 texture dimensions exceed the D3D12 limits");
    }
    D3D12_RESOURCE_DESC desc{};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    desc.Width = width;
    desc.Height = height;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;

    auto resource = std::make_unique<Texture2D::Resource>();
    UINT64 row_bytes = 0;
    UINT64 staging_bytes = 0;
    state_->device->GetCopyableFootprints(
        &desc, 0, 1, 0, &resource->footprint, &resource->rows, &row_bytes, &staging_bytes);
    if (resource->rows != height || row_bytes != width * 4u ||
        staging_bytes == 0 || staging_bytes == UINT64_MAX ||
        staging_bytes > std::numeric_limits<std::size_t>::max()) {
        throw std::runtime_error("D3D12 returned an invalid RGBA8 texture footprint");
    }
    resource->owner = state_;
    resource->texture = state_->allocate(desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON);
    resource->row_bytes = static_cast<std::size_t>(row_bytes);
    resource->staging_bytes = static_cast<std::size_t>(staging_bytes);
    return Texture2D(std::move(resource));
}

const Device::Texture2D::Resource& Device::check_texture(const Texture2D& texture) const {
    if (!texture.resource_ || texture.resource_->owner != state_) {
        throw std::invalid_argument("Texture does not belong to this RHI device");
    }
    return *texture.resource_;
}

void Device::upload(const Texture2D& destination, std::span<const std::byte> pixels) const {
    const auto& texture = check_texture(destination);
    if (pixels.size() != texture.rows * texture.row_bytes) {
        throw std::invalid_argument("RGBA8 upload requires exactly width * height * 4 bytes");
    }
    const auto staging = state_->allocate_buffer(
        texture.staging_bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ);
    const D3D12_RANGE no_reads{0, 0};
    void* mapped = nullptr;
    check(staging->Map(0, &no_reads, &mapped), "Map texture upload buffer");
    auto* rows = static_cast<std::byte*>(mapped) + static_cast<std::size_t>(texture.footprint.Offset);
    const std::size_t pitch = texture.footprint.Footprint.RowPitch;
    for (UINT row = 0; row < texture.rows; ++row) {
        std::memcpy(rows + row * pitch, pixels.data() + row * texture.row_bytes, texture.row_bytes);
    }
    const D3D12_RANGE written{0, texture.staging_bytes};
    staging->Unmap(0, &written);
    state_->copy_texture(texture.texture, staging, texture.footprint, D3D12_RESOURCE_STATE_COPY_DEST);
}

std::vector<std::byte> Device::readback(const Texture2D& source) const {
    const auto& texture = check_texture(source);
    std::vector<std::byte> pixels(texture.rows * texture.row_bytes);
    const auto staging = state_->allocate_buffer(
        texture.staging_bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST);
    state_->copy_texture(texture.texture, staging, texture.footprint, D3D12_RESOURCE_STATE_COPY_SOURCE);
    const D3D12_RANGE read{0, texture.staging_bytes};
    void* mapped = nullptr;
    check(staging->Map(0, &read, &mapped), "Map texture readback buffer");
    const auto* rows = static_cast<const std::byte*>(mapped) + static_cast<std::size_t>(texture.footprint.Offset);
    const std::size_t pitch = texture.footprint.Footprint.RowPitch;
    for (UINT row = 0; row < texture.rows; ++row) {
        std::memcpy(pixels.data() + row * texture.row_bytes, rows + row * pitch, texture.row_bytes);
    }
    const D3D12_RANGE no_writes{0, 0};
    staging->Unmap(0, &no_writes);
    return pixels;
}

} // namespace project6::rhi

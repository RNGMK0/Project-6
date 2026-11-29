#include "project6/native_pixel_lowering.hpp"
#include "project6/priv_root_signature.hpp"
#include "project6/shader_container.hpp"

#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <stdexcept>

namespace {

using Microsoft::WRL::ComPtr;
using project6::inspection::inventory_shader_container;
using project6::inspection::lower_native_pixel_shader;
using project6::inspection::NativePixelExport;
using project6::inspection::native_float32_pixel_container_bytes;
using project6::inspection::native_float32_pixel_file_offset;
using project6::inspection::native_uint32_pixel_container_bytes;
using project6::inspection::native_uint32_pixel_file_offset;
using project6::rhi::serialize_d3d12_priv_direct_root_signature;

constexpr UINT width = 3;
constexpr auto command_type = D3D12_COMMAND_LIST_TYPE_DIRECT;

struct PixelFixture {
    NativePixelExport variant;
    std::size_t file_offset;
    std::size_t container_bytes;
    DXGI_FORMAT format;
    std::string_view format_name;
    std::array<std::uint32_t, width> value_bits;
};

constexpr PixelFixture float32_fixture{
    NativePixelExport::Float32R, native_float32_pixel_file_offset, native_float32_pixel_container_bytes,
    DXGI_FORMAT_R32_FLOAT, "R32_FLOAT", {std::bit_cast<std::uint32_t>(-2.5f), std::bit_cast<std::uint32_t>(0.125f),
                                      std::bit_cast<std::uint32_t>(1.75f)},
};
constexpr PixelFixture uint32_fixture{
    NativePixelExport::UInt32R, native_uint32_pixel_file_offset, native_uint32_pixel_container_bytes,
    DXGI_FORMAT_R32_UINT, "R32_UINT", {0xbf800000u, 0x40200000u, 0x3f800123u},
};

constexpr char authored_vertex_hlsl[] = R"hlsl(
struct VertexOutput {
    float4 position : SV_Position;
#ifdef P6_UINT32_TEST
    nointerpolation float4 sample_value : TEXCOORD0;
#else
    nointerpolation float sample_value : TEXCOORD0;
#endif
};

VertexOutput main(uint id : SV_VertexID) {
    const float2 corners[6] = {
        float2(0, 0), float2(0, 1), float2(1, 0),
        float2(1, 0), float2(0, 1), float2(1, 1)
    };
    uint cell = id / 6;
    float2 corner = corners[id % 6];
    VertexOutput vertex;
    vertex.position = float4((cell + corner.x) * (2.0f / 3.0f) - 1.0f, 1.0f - 2.0f * corner.y, 0.0f, 1.0f);
#ifdef P6_UINT32_TEST
    const uint sample_bits[3] = {0xbf800000u, 0x40200000u, 0x3f800123u};
    float flat_source = id % 3 == 0 ? asfloat(sample_bits[cell]) : -42.0f;
    vertex.sample_value = float4(flat_source, 0.5f, 0.25f, 1.0f);
#else
    const float samples[3] = {-2.5f, 0.125f, 1.75f};
    vertex.sample_value = samples[cell];
#endif
    return vertex;
}
)hlsl";

void check(HRESULT status, const char* label) {
    if (FAILED(status)) {
        std::ostringstream error;
        error << label << " failed (HRESULT 0x" << std::hex << static_cast<UINT>(status) << ')';
        throw std::runtime_error(error.str());
    }
}

std::vector<std::byte> read_shader(const char* path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    if (size <= 0) {
        throw std::runtime_error("Could not open a compiled shader");
    }
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        throw std::runtime_error("Could not read a compiled shader");
    }
    return bytes;
}

std::vector<std::byte> verified_root_signature(const char* image_path, const PixelFixture& fixture) {
    constexpr auto max_container_bytes = native_uint32_pixel_container_bytes;
    static_assert(native_float32_pixel_container_bytes <= max_container_bytes);
    std::array<std::byte, max_container_bytes> storage{};
    const auto original = std::span(storage).first(fixture.container_bytes);
    std::ifstream image(image_path, std::ios::binary);
    image.seekg(static_cast<std::streamoff>(fixture.file_offset));
    if (!image.read(reinterpret_cast<char*>(original.data()), static_cast<std::streamsize>(original.size()))) {
        throw std::runtime_error("Could not read the verified shader range in the local image");
    }
    const auto lowered = lower_native_pixel_shader(original, fixture.variant);
    if (lowered.target_format != fixture.format_name) {
        throw std::runtime_error("The matched shader did not select the fixture's scalar target");
    }
    const auto inventory = inventory_shader_container(original);
    const auto priv = std::ranges::find_if(inventory.parts, [](const auto& part) {
        return part.priv_root_signature.has_value();
    });
    if (priv == inventory.parts.end()) {
        throw std::runtime_error("The verified DXBC is missing its compact root signature");
    }
    return serialize_d3d12_priv_direct_root_signature(
        std::span<const std::byte>(original).subspan(priv->header_offset + 8, priv->size_bytes));
}

ComPtr<ID3D12Device> create_warp_device() {
    ComPtr<ID3D12Debug> debug;
    if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(debug.GetAddressOf())))) {
        debug->EnableDebugLayer();
    }
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<ID3D12Device> device;
    check(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())), "Create DXGI factory");
    check(factory->EnumWarpAdapter(IID_PPV_ARGS(adapter.GetAddressOf())), "Select WARP adapter");
    check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(device.GetAddressOf())),
          "Create WARP device");
    return device;
}

void report_debug_messages(ID3D12Device& device) {
    ComPtr<ID3D12InfoQueue> messages;
    if (FAILED(device.QueryInterface(IID_PPV_ARGS(messages.GetAddressOf())))) {
        return;
    }
    for (UINT64 i = 0; i < messages->GetNumStoredMessagesAllowedByRetrievalFilter(); ++i) {
        SIZE_T size{};
        if (FAILED(messages->GetMessage(i, nullptr, &size))) {
            continue;
        }
        std::vector<std::byte> buffer(size);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(buffer.data());
        if (SUCCEEDED(messages->GetMessage(i, message, &size))) {
            std::cerr << message->pDescription << '\n';
        }
    }
}

ComPtr<ID3D12Resource> allocate(ID3D12Device& device, const D3D12_RESOURCE_DESC& desc,
                               D3D12_HEAP_TYPE type, D3D12_RESOURCE_STATES initial_state) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = type;
    heap.CreationNodeMask = 1;
    heap.VisibleNodeMask = 1;
    ComPtr<ID3D12Resource> resource;
    check(device.CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, initial_state, nullptr,
                                          IID_PPV_ARGS(resource.GetAddressOf())), "Allocate WARP resource");
    return resource;
}

void submit_and_drain(ID3D12Device& device, ID3D12CommandQueue& queue, ID3D12CommandList& list) {
    ComPtr<ID3D12Fence> fence;
    check(device.CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence.GetAddressOf())), "Create WARP fence");
    const std::unique_ptr<void, decltype(&CloseHandle)> event(CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle);
    if (!event) {
        check(HRESULT_FROM_WIN32(GetLastError()), "Create WARP fence event");
    }
    check(fence->SetEventOnCompletion(1, event.get()), "Register WARP fence event");
    ID3D12CommandList* lists[]{&list};
    queue.ExecuteCommandLists(1, lists);
    const auto signal = queue.Signal(fence.Get(), 1);
    if (FAILED(signal) || WaitForSingleObject(event.get(), 20000) != WAIT_OBJECT_0 || fence->GetCompletedValue() != 1) {
        std::cerr << "WARP draw never reached a valid fence completion, signal HRESULT 0x" << std::hex
                  << static_cast<UINT>(signal) << ", device HRESULT 0x" << static_cast<UINT>(device.GetDeviceRemovedReason())
                  << '\n' << std::flush;
        // Keep submitted COM objects alive until the failed process is torn down.
        std::quick_exit(EXIT_FAILURE);
    }
}

void verify_pixels(ID3D12Resource& readback, UINT64 data_offset, const PixelFixture& fixture) {
    std::array<std::uint32_t, width> actual{};
    constexpr auto size = sizeof(actual);
    const auto offset = static_cast<SIZE_T>(data_offset);
    const D3D12_RANGE bytes_read{offset, offset + size};
    const D3D12_RANGE no_write{0, 0};
    void* mapped{};
    check(readback.Map(0, &bytes_read, &mapped), "Map WARP output readback");
    std::memcpy(actual.data(), static_cast<const std::byte*>(mapped) + offset, size);
    readback.Unmap(0, &no_write);
    for (std::size_t x = 0; x < actual.size(); ++x) {
        const auto wanted_bits = fixture.value_bits[x];
        if (actual[x] != wanted_bits) {
            std::ostringstream error;
            error << fixture.format_name << " pixel " << x << " expected bits 0x" << std::hex << wanted_bits
                  << ", got 0x" << actual[x];
            throw std::runtime_error(error.str());
        }
    }
    std::cout << "WARP bitwise " << fixture.format_name << " readback with original PRIV and authored geometry:";
    for (const auto bits : actual) {
        if (fixture.variant == NativePixelExport::UInt32R) {
            std::cout << " 0x" << std::hex << bits;
        } else {
            std::cout << ' ' << std::bit_cast<float>(bits);
        }
    }
    std::cout << '\n';
}

void verify(const char* pixel_path, const char* vertex_path, const char* image_path, const PixelFixture& fixture) {
    const auto signature = verified_root_signature(image_path, fixture);
    const auto pixel = read_shader(pixel_path);
    const auto vertex = read_shader(vertex_path);
    const auto device = create_warp_device();

    ComPtr<ID3D12RootSignature> root;
    check(device->CreateRootSignature(0, signature.data(), signature.size(), IID_PPV_ARGS(root.GetAddressOf())),
          "Create the translated original root signature");
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline_desc{};
    pipeline_desc.pRootSignature = root.Get();
    pipeline_desc.VS = {vertex.data(), vertex.size()};
    pipeline_desc.PS = {pixel.data(), pixel.size()};
    pipeline_desc.SampleMask = UINT_MAX;
    auto& blend = pipeline_desc.BlendState.RenderTarget[0];
    blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_ZERO;
    blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    blend.LogicOp = D3D12_LOGIC_OP_NOOP;
    blend.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_RED;
    pipeline_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pipeline_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pipeline_desc.RasterizerState.DepthClipEnable = TRUE;
    pipeline_desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    pipeline_desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    pipeline_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pipeline_desc.NumRenderTargets = 1;
    pipeline_desc.RTVFormats[0] = fixture.format;
    pipeline_desc.SampleDesc.Count = 1;
    ComPtr<ID3D12PipelineState> pipeline;
    const auto result = device->CreateGraphicsPipelineState(&pipeline_desc, IID_PPV_ARGS(pipeline.GetAddressOf()));
    if (FAILED(result)) {
        report_debug_messages(*device.Get());
    }
    check(result, "Create WARP graphics pipeline from the lowered PC DXIL");

    D3D12_RESOURCE_DESC image_desc{};
    image_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    image_desc.Width = width;
    image_desc.Height = image_desc.DepthOrArraySize = image_desc.MipLevels = 1;
    image_desc.Format = fixture.format;
    image_desc.SampleDesc.Count = 1;
    image_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    const auto image = allocate(*device.Get(), image_desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 byte_count{};
    device->GetCopyableFootprints(&image_desc, 0, 1, 0, &footprint, nullptr, nullptr, &byte_count);

    D3D12_RESOURCE_DESC buffer_desc{};
    buffer_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer_desc.Width = byte_count;
    buffer_desc.Height = buffer_desc.DepthOrArraySize = buffer_desc.MipLevels = 1;
    buffer_desc.SampleDesc.Count = 1;
    buffer_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    const auto readback = allocate(*device.Get(), buffer_desc, D3D12_HEAP_TYPE_READBACK,
                                   D3D12_RESOURCE_STATE_COPY_DEST);

    const D3D12_DESCRIPTOR_HEAP_DESC heap_desc{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1};
    ComPtr<ID3D12DescriptorHeap> heap;
    check(device->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(heap.GetAddressOf())), "Create WARP RTV heap");
    const auto rtv = heap->GetCPUDescriptorHandleForHeapStart();
    device->CreateRenderTargetView(image.Get(), nullptr, rtv);

    const D3D12_COMMAND_QUEUE_DESC queue_desc{command_type};
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commands;
    check(device->CreateCommandQueue(&queue_desc, IID_PPV_ARGS(queue.GetAddressOf())), "Create WARP graphics queue");
    check(device->CreateCommandAllocator(command_type, IID_PPV_ARGS(allocator.GetAddressOf())),
          "Create WARP graphics allocator");
    check(device->CreateCommandList(0, command_type, allocator.Get(), pipeline.Get(),
                                     IID_PPV_ARGS(commands.GetAddressOf())), "Create WARP graphics commands");
    commands->SetGraphicsRootSignature(root.Get());
    constexpr D3D12_VIEWPORT viewport{0, 0, static_cast<float>(width), 1, 0, 1};
    constexpr D3D12_RECT scissor{0, 0, static_cast<LONG>(width), 1};
    commands->RSSetViewports(1, &viewport);
    commands->RSSetScissorRects(1, &scissor);
    commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    commands->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    constexpr float clear[4]{};
    commands->ClearRenderTargetView(rtv, clear, 0, nullptr);
    commands->DrawInstanced(width * 6, 1, 0, 0);

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {image.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                          D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE};
    commands->ResourceBarrier(1, &barrier);
    const D3D12_TEXTURE_COPY_LOCATION source{image.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    D3D12_TEXTURE_COPY_LOCATION destination{readback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    destination.PlacedFootprint = footprint;
    commands->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    check(commands->Close(), "Close WARP graphics commands");
    submit_and_drain(*device.Get(), *queue.Get(), *commands.Get());
    verify_pixels(*readback.Get(), footprint.Offset, fixture);
}

} // namespace

int main(int argc, char** argv) {
    const bool emit_float_vs = argc == 2 && std::string_view(argv[1]) == "--emit-vs";
    const bool emit_uint_vs = argc == 3 && std::string_view(argv[1]) == "--emit-vs" &&
                              std::string_view(argv[2]) == "--uint32";
    if (emit_float_vs || emit_uint_vs) {
        if (emit_uint_vs) {
            std::cout << "#define P6_UINT32_TEST 1\n";
        }
        std::cout << authored_vertex_hlsl;
        return 0;
    }
    const bool uint32 = argc == 5 && std::string_view(argv[4]) == "--uint32";
    if (argc != 4 && !uint32) {
        std::cerr << "Usage: p6_d3d12_native_pixel_test <pixel.dxil> <vertex.dxil> <local_title_image> [--uint32]\n"
                  << "       p6_d3d12_native_pixel_test --emit-vs [--uint32]\n";
        return 2;
    }
    try {
        verify(argv[1], argv[2], argv[3], uint32 ? uint32_fixture : float32_fixture);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

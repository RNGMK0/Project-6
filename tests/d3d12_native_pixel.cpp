#include "project6/native_pixel_lowering.hpp"
#include "project6/native_vertex_lowering.hpp"
#include "project6/priv_root_signature.hpp"
#include "project6/rhi.hpp"
#include "project6/shader_container.hpp"

#include <windows.h>
#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace {

using Microsoft::WRL::ComPtr;
using project6::inspection::inventory_shader_container;
using project6::inspection::lower_native_pixel_shader;
using project6::inspection::lower_native_vertex_shader;
using project6::inspection::NativePixelExport;
using project6::inspection::native_alpha8_pixel_container_bytes;
using project6::inspection::native_alpha8_pixel_file_offset;
using project6::inspection::native_float32_pixel_container_bytes;
using project6::inspection::native_float32_pixel_file_offset;
using project6::inspection::native_uint32_pixel_container_bytes;
using project6::inspection::native_uint32_pixel_file_offset;
using project6::inspection::native_uint32_vertex_container_bytes;
using project6::inspection::native_uint32_vertex_file_offset;
using project6::inspection::validate_native_vertex_shader_backing;
using project6::rhi::Adapter;
using project6::rhi::Device;
using project6::rhi::serialize_d3d12_priv_direct_root_signature;

constexpr UINT width = 3;
constexpr UINT paired_width = 10;
constexpr UINT alpha8_width = 3840;
constexpr UINT paired_height = 12;
constexpr UINT alpha8_height = 2160;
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
constexpr PixelFixture alpha8_fixture{
    NativePixelExport::Abgr32A8, native_alpha8_pixel_file_offset, native_alpha8_pixel_container_bytes,
    DXGI_FORMAT_A8_UNORM, "A8_UNORM", {},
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

void read_title_range(const char* image_path, std::size_t offset, std::span<std::byte> bytes) {
    std::ifstream image(image_path, std::ios::binary);
    image.seekg(static_cast<std::streamoff>(offset));
    if (!image.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        throw std::runtime_error("Could not read the verified shader range in the local image");
    }
}

std::vector<std::byte> translate_priv(std::span<const std::byte> original) {
    const auto inventory = inventory_shader_container(original);
    const auto priv = std::ranges::find_if(inventory.parts, [](const auto& part) {
        return part.priv_root_signature.has_value();
    });
    if (priv == inventory.parts.end()) {
        throw std::runtime_error("The verified DXBC is missing its compact root signature");
    }
    return serialize_d3d12_priv_direct_root_signature(original.subspan(priv->header_offset + 8, priv->size_bytes));
}

std::vector<std::byte> verified_root_signature(const char* image_path, const PixelFixture& fixture, bool paired) {
    constexpr auto max_pixel_bytes = (std::max)({native_float32_pixel_container_bytes,
        native_uint32_pixel_container_bytes, native_alpha8_pixel_container_bytes});
    std::array<std::byte, max_pixel_bytes> storage{};
    const auto original_pixel = std::span(storage).first(fixture.container_bytes);
    read_title_range(image_path, fixture.file_offset, original_pixel);
    const auto lowered = lower_native_pixel_shader(original_pixel, fixture.variant);
    if (lowered.target_format != fixture.format_name) {
        throw std::runtime_error("The matched shader did not select the fixture's scalar target");
    }
    if (paired) {
        std::array<std::byte, native_uint32_vertex_container_bytes> original_vertex{};
        read_title_range(image_path, native_uint32_vertex_file_offset, original_vertex);
        (void)lower_native_vertex_shader(original_vertex);
        // Paired runs use the exact VS PRIV. The PS sibling enables IA.
        return translate_priv(original_vertex);
    }
    return translate_priv(original_pixel);
}

ComPtr<IDXGIAdapter1> select_hardware_adapter(IDXGIFactory4& factory) {
    ComPtr<IDXGIFactory6> preferred;
    (void)factory.QueryInterface(IID_PPV_ARGS(preferred.GetAddressOf()));
    ComPtr<IDXGIAdapter1> candidate;
    for (UINT index = 0; ; ++index) {
        const auto result = preferred
            ? preferred->EnumAdapterByGpuPreference(index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                    IID_PPV_ARGS(candidate.ReleaseAndGetAddressOf()))
            : factory.EnumAdapters1(index, candidate.ReleaseAndGetAddressOf());
        if (result == DXGI_ERROR_NOT_FOUND) {
            throw std::runtime_error("No D3D12-capable hardware adapter was found");
        }
        check(result, "Enumerate DXGI hardware adapters");
        DXGI_ADAPTER_DESC1 desc{};
        check(candidate->GetDesc1(&desc), "Describe DXGI adapter candidate");
        if (!(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) &&
            SUCCEEDED(D3D12CreateDevice(candidate.Get(), D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), nullptr))) {
            return candidate;
        }
    }
}

ComPtr<ID3D12Device> create_test_device(Adapter kind) {
    if (kind == Adapter::Hardware) {
        Device::enable_gpu_validation();
    } else {
        ComPtr<ID3D12Debug> debug;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(debug.GetAddressOf())))) {
            debug->EnableDebugLayer();
        }
    }
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter1> adapter;
    check(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())), "Create DXGI factory");
    if (kind == Adapter::Hardware) {
        adapter = select_hardware_adapter(*factory.Get());
        DXGI_ADAPTER_DESC1 desc{};
        check(adapter->GetDesc1(&desc), "Describe the selected hardware adapter");
        const auto luid = (static_cast<std::uint64_t>(static_cast<std::uint32_t>(desc.AdapterLuid.HighPart)) << 32) |
                          desc.AdapterLuid.LowPart;
        std::wcout << L"Hardware DXGI adapter " << desc.Description << L" (PCI " << std::hex << desc.VendorId
                   << L':' << desc.DeviceId << L", subsystem " << desc.SubSysId << L", LUID 0x" << luid
                   << std::dec << L", dedicated VRAM " << desc.DedicatedVideoMemory / (1024 * 1024) << L" MiB)\n";
    } else {
        check(factory->EnumWarpAdapter(IID_PPV_ARGS(adapter.GetAddressOf())), "Select WARP adapter");
    }
    ComPtr<ID3D12Device> device;
    check(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(device.GetAddressOf())),
          "Create D3D12 fixture device");
    return device;
}

void report_debug_messages(ID3D12Device& device, bool require_clean = false) {
    ComPtr<ID3D12InfoQueue> messages;
    const auto queue_result = device.QueryInterface(IID_PPV_ARGS(messages.GetAddressOf()));
    if (require_clean) {
        check(queue_result, "Get D3D12 GPU validation info queue");
        if (messages->GetNumMessagesDiscardedByMessageCountLimit() != 0) {
            throw std::runtime_error("D3D12 GPU validation info queue overflowed");
        }
    } else if (FAILED(queue_result)) {
        return;
    }
    bool has_errors = false;
    for (UINT64 i = 0; i < messages->GetNumStoredMessagesAllowedByRetrievalFilter(); ++i) {
        SIZE_T size{};
        const auto size_result = messages->GetMessage(i, nullptr, &size);
        if (require_clean) {
            check(size_result, "Read D3D12 GPU validation message size");
        }
        if (FAILED(size_result)) {
            continue;
        }
        std::vector<std::byte> buffer(size);
        auto* message = reinterpret_cast<D3D12_MESSAGE*>(buffer.data());
        const auto read_result = messages->GetMessage(i, message, &size);
        if (require_clean) {
            check(read_result, "Read D3D12 GPU validation message");
        }
        if (FAILED(read_result)) {
            continue;
        }
        const bool error = message->Severity == D3D12_MESSAGE_SEVERITY_ERROR ||
                           message->Severity == D3D12_MESSAGE_SEVERITY_CORRUPTION;
        has_errors |= error;
        if (!require_clean || error) {
            std::cerr << message->pDescription << '\n';
        }
    }
    if (require_clean && has_errors) {
        throw std::runtime_error("D3D12 GPU validation reported errors in the paired fixture");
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
                                          IID_PPV_ARGS(resource.GetAddressOf())), "Allocate D3D12 fixture resource");
    return resource;
}

D3D12_RESOURCE_DESC buffer_description(UINT64 size) {
    D3D12_RESOURCE_DESC buffer{};
    buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buffer.Width = size;
    buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = 1;
    buffer.SampleDesc.Count = 1;
    buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    return buffer;
}

struct PairedInput {
    ComPtr<ID3D12Resource> vertices;
    std::uint32_t value_bits;
};

PairedInput upload_paired_vertices(ID3D12Device& device, bool valid_varying, bool alpha8) {
    constexpr UINT position_base = 64;
    constexpr UINT position_stride = 28;
    constexpr UINT varying_base = 192;
    constexpr UINT varying_stride = 40;
    constexpr auto word = sizeof(std::uint32_t);
    constexpr std::array<std::array<float, 3>, 3> positions{{
        {-1.0f, 1.0f, 0.25f}, {3.0f, 1.0f, 0.25f}, {-1.0f, -3.0f, 0.25f},
    }};
    std::array<std::array<std::uint32_t, 4>, 3> varyings{{
        {0x3f800123u, 0x3e000000u, 0x3f000000u, 0x3f800000u},
        {0xbf800000u, 0x3e800000u, 0x3f800000u, 0x3f000000u},
        {0x40200000u, 0x3f000000u, 0x3e800000u, 0x3e000000u},
    }};
    auto wanted_bits = varyings[0][0];
    if (alpha8) {
        // Flat output from the provoking vertex stores 0.25 alpha in A8.
        // The red channel is 1.0, so red routing would differ visibly.
        varyings[0] = {0x3f800000u, 0x3e000000u, 0x3f000000u, 0x3e800000u};
        wanted_bits = 0x40u;
    }

    std::array<std::uint32_t, 128> data;
    data.fill(0x7fc00000u);
    data[0] = (position_base << 7) | (position_stride << 3) | 3u;
    data[12 / word] = (varying_base << 7) | (varying_stride << 3) | (valid_varying ? 4u : 3u);
    for (std::size_t i = 0; i < positions.size(); ++i) {
        std::memcpy(data.data() + (position_base + i * position_stride) / word, positions[i].data(), sizeof(positions[i]));
        std::memcpy(data.data() + (varying_base + i * varying_stride) / word, varyings[i].data(), sizeof(varyings[i]));
    }
    if (!validate_native_vertex_shader_backing(std::as_bytes(std::span(data)), 0, 3)) {
        throw std::runtime_error("Authored vertex backing failed the verified VS bounds contract");
    }

    auto vertices = allocate(device, buffer_description(sizeof(data)), D3D12_HEAP_TYPE_UPLOAD,
                             D3D12_RESOURCE_STATE_GENERIC_READ);
    constexpr D3D12_RANGE no_read{0, 0};
    constexpr D3D12_RANGE written{0, sizeof(data)};
    void* mapped{};
    check(vertices->Map(0, &no_read, &mapped), "Map authored raw vertex upload");
    std::memcpy(mapped, data.data(), sizeof(data));
    vertices->Unmap(0, &written);
    return {std::move(vertices), valid_varying ? wanted_bits : 0u};
}

void submit_and_drain(ID3D12Device& device, ID3D12CommandQueue& queue, ID3D12CommandList& list) {
    ComPtr<ID3D12Fence> fence;
    check(device.CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(fence.GetAddressOf())), "Create D3D12 fixture fence");
    const std::unique_ptr<void, decltype(&CloseHandle)> event(CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle);
    if (!event) {
        check(HRESULT_FROM_WIN32(GetLastError()), "Create D3D12 fixture fence event");
    }
    check(fence->SetEventOnCompletion(1, event.get()), "Register D3D12 fixture fence event");
    ID3D12CommandList* lists[]{&list};
    queue.ExecuteCommandLists(1, lists);
    const auto signal = queue.Signal(fence.Get(), 1);
    if (FAILED(signal) || WaitForSingleObject(event.get(), 20000) != WAIT_OBJECT_0 || fence->GetCompletedValue() != 1) {
        std::cerr << "D3D12 fixture draw never reached a valid fence completion, signal HRESULT 0x" << std::hex
                  << static_cast<UINT>(signal) << ", device HRESULT 0x" << static_cast<UINT>(device.GetDeviceRemovedReason())
                  << '\n' << std::flush;
        // Keep submitted COM objects alive until the failed process is torn down.
        std::quick_exit(EXIT_FAILURE);
    }
}

void verify_pixels(ID3D12Resource& readback, const D3D12_PLACED_SUBRESOURCE_FOOTPRINT& footprint,
                   const PixelFixture& fixture, const PairedInput* paired, std::string_view adapter_name) {
    const auto row_width = footprint.Footprint.Width;
    const auto row_count = footprint.Footprint.Height;
    const bool alpha8 = fixture.format == DXGI_FORMAT_A8_UNORM;
    const auto bytes_per_pixel = alpha8 ? sizeof(std::byte) : sizeof(std::uint32_t);
    const auto row_bytes = static_cast<SIZE_T>(row_width) * bytes_per_pixel;
    const auto row_pitch = static_cast<SIZE_T>(footprint.Footprint.RowPitch);
    const auto offset = static_cast<SIZE_T>(footprint.Offset);
    const auto pixel_count = static_cast<std::size_t>(row_width) * row_count;
    std::vector<std::byte> actual(pixel_count * bytes_per_pixel);
    const D3D12_RANGE bytes_read{offset, offset + row_pitch * (row_count - 1) + row_bytes};
    const D3D12_RANGE no_write{0, 0};
    void* mapped{};
    check(readback.Map(0, &bytes_read, &mapped), "Map D3D12 fixture readback");
    for (std::size_t row = 0; row < row_count; ++row) {
        std::memcpy(actual.data() + row * row_bytes,
                    static_cast<const std::byte*>(mapped) + offset + row * row_pitch, row_bytes);
    }
    readback.Unmap(0, &no_write);
    if (alpha8) {
        const auto wanted_alpha = static_cast<std::byte>(paired->value_bits);
        const auto mismatch = std::ranges::find_if(actual, [wanted_alpha](std::byte value) {
            return value != wanted_alpha;
        });
        if (mismatch != actual.end()) {
            std::ostringstream error;
            error << "A8_UNORM pixel " << std::distance(actual.begin(), mismatch) << " expected alpha byte 0x"
                  << std::hex << paired->value_bits << ", got 0x" << std::to_integer<unsigned>(*mismatch);
            throw std::runtime_error(error.str());
        }
        std::cout << adapter_name << " paired original shader lowering with VS PRIV and authored vertex buffer matched all "
                  << pixel_count << " A8_UNORM alpha bytes (0x" << std::hex << paired->value_bits << std::dec << ")\n";
        return;
    }
    const auto value_at = [&](std::size_t index) {
        std::uint32_t bits{};
        std::memcpy(&bits, actual.data() + index * sizeof(bits), sizeof(bits));
        return bits;
    };
    for (std::size_t x = 0; x < pixel_count; ++x) {
        const auto wanted_bits = paired ? paired->value_bits : fixture.value_bits[x];
        const auto actual_bits = value_at(x);
        if (actual_bits != wanted_bits) {
            std::ostringstream error;
            error << fixture.format_name << " pixel " << x << " expected bits 0x" << std::hex << wanted_bits
                  << ", got 0x" << actual_bits;
            throw std::runtime_error(error.str());
        }
    }
    if (paired) {
        std::cout << adapter_name << " paired original shader lowering with VS PRIV and authored vertex buffer matched all "
                  << pixel_count << " R32_UINT pixels (0x" << std::hex << paired->value_bits << std::dec << ")\n";
        return;
    }
    std::cout << adapter_name << " bitwise " << fixture.format_name
              << " readback with original PRIV and authored geometry:";
    for (std::size_t x = 0; x < pixel_count; ++x) {
        const auto bits = value_at(x);
        if (fixture.variant == NativePixelExport::UInt32R) {
            std::cout << " 0x" << std::hex << bits;
        } else {
            std::cout << ' ' << std::bit_cast<float>(bits);
        }
    }
    std::cout << '\n';
}

ComPtr<ID3D12PipelineState> create_pipeline(ID3D12Device& device, ID3D12RootSignature* root,
                                          std::span<const std::byte> pixel, std::span<const std::byte> vertex,
                                          DXGI_FORMAT format) {
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline_desc{};
    pipeline_desc.pRootSignature = root;
    pipeline_desc.VS = {vertex.data(), vertex.size()};
    pipeline_desc.PS = {pixel.data(), pixel.size()};
    pipeline_desc.SampleMask = UINT_MAX;
    auto& blend = pipeline_desc.BlendState.RenderTarget[0];
    blend.SrcBlend = blend.SrcBlendAlpha = D3D12_BLEND_ONE;
    blend.DestBlend = blend.DestBlendAlpha = D3D12_BLEND_ZERO;
    blend.BlendOp = blend.BlendOpAlpha = D3D12_BLEND_OP_ADD;
    blend.LogicOp = D3D12_LOGIC_OP_NOOP;
    blend.RenderTargetWriteMask = static_cast<UINT8>(format == DXGI_FORMAT_A8_UNORM
        ? D3D12_COLOR_WRITE_ENABLE_ALL : D3D12_COLOR_WRITE_ENABLE_RED);
    pipeline_desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pipeline_desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pipeline_desc.RasterizerState.DepthClipEnable = TRUE;
    pipeline_desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
    pipeline_desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
    pipeline_desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pipeline_desc.NumRenderTargets = 1;
    pipeline_desc.RTVFormats[0] = format;
    pipeline_desc.SampleDesc.Count = 1;
    ComPtr<ID3D12PipelineState> pipeline;
    const auto result = device.CreateGraphicsPipelineState(&pipeline_desc, IID_PPV_ARGS(pipeline.GetAddressOf()));
    if (FAILED(result)) {
        report_debug_messages(device);
    }
    check(result, "Create D3D12 graphics pipeline from the lowered PC DXIL");
    return pipeline;
}

void draw_and_verify(ID3D12Device& device, ID3D12RootSignature* root, ID3D12PipelineState* pipeline,
                     const PixelFixture& fixture, const PairedInput* paired, std::string_view adapter_name) {
    const bool alpha8 = fixture.format == DXGI_FORMAT_A8_UNORM;
    const UINT render_width = alpha8 ? alpha8_width : (paired ? paired_width : width);
    const UINT render_height = alpha8 ? alpha8_height : (paired ? paired_height : 1u);

    D3D12_RESOURCE_DESC image_desc{};
    image_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    image_desc.Width = render_width;
    image_desc.Height = render_height;
    image_desc.DepthOrArraySize = image_desc.MipLevels = 1;
    image_desc.Format = fixture.format;
    image_desc.SampleDesc.Count = 1;
    image_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
    const auto image = allocate(device, image_desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_RENDER_TARGET);
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 byte_count{};
    device.GetCopyableFootprints(&image_desc, 0, 1, 0, &footprint, nullptr, nullptr, &byte_count);

    const auto readback = allocate(device, buffer_description(byte_count), D3D12_HEAP_TYPE_READBACK,
                                   D3D12_RESOURCE_STATE_COPY_DEST);

    const D3D12_DESCRIPTOR_HEAP_DESC heap_desc{D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1};
    ComPtr<ID3D12DescriptorHeap> heap;
    check(device.CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(heap.GetAddressOf())), "Create D3D12 fixture RTV heap");
    const auto rtv = heap->GetCPUDescriptorHandleForHeapStart();
    device.CreateRenderTargetView(image.Get(), nullptr, rtv);

    const D3D12_COMMAND_QUEUE_DESC queue_desc{command_type};
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> commands;
    check(device.CreateCommandQueue(&queue_desc, IID_PPV_ARGS(queue.GetAddressOf())), "Create D3D12 fixture graphics queue");
    check(device.CreateCommandAllocator(command_type, IID_PPV_ARGS(allocator.GetAddressOf())),
          "Create D3D12 fixture graphics allocator");
    check(device.CreateCommandList(0, command_type, allocator.Get(), pipeline,
                                     IID_PPV_ARGS(commands.GetAddressOf())), "Create D3D12 fixture graphics commands");
    commands->SetGraphicsRootSignature(root);
    if (paired) {
        commands->SetGraphicsRootShaderResourceView(0, paired->vertices->GetGPUVirtualAddress());
    }
    const D3D12_VIEWPORT viewport{0, 0, static_cast<float>(render_width), static_cast<float>(render_height), 0, 1};
    const D3D12_RECT scissor{0, 0, static_cast<LONG>(render_width), static_cast<LONG>(render_height)};
    commands->RSSetViewports(1, &viewport);
    commands->RSSetScissorRects(1, &scissor);
    commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    commands->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
    const float clear[4]{alpha8 ? 1.0f : 17.0f, 0.0f, 0.0f, 1.0f};
    commands->ClearRenderTargetView(rtv, clear, 0, nullptr);
    commands->DrawInstanced(paired ? 3u : width * 6, 1, 0, 0);

    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition = {image.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                          D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE};
    commands->ResourceBarrier(1, &barrier);
    const D3D12_TEXTURE_COPY_LOCATION source{image.Get(), D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX};
    D3D12_TEXTURE_COPY_LOCATION destination{readback.Get(), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT};
    destination.PlacedFootprint = footprint;
    commands->CopyTextureRegion(&destination, 0, 0, 0, &source, nullptr);
    check(commands->Close(), "Close D3D12 fixture graphics commands");
    submit_and_drain(device, *queue.Get(), *commands.Get());
    verify_pixels(*readback.Get(), footprint, fixture, paired, adapter_name);
}

void verify(const char* pixel_path, const char* vertex_path, const char* image_path, const PixelFixture& fixture,
            bool paired, Adapter adapter) {
    const auto signature = verified_root_signature(image_path, fixture, paired);
    const auto pixel = read_shader(pixel_path);
    const auto vertex = read_shader(vertex_path);
    const auto device = create_test_device(adapter);
    const std::string_view adapter_name = adapter == Adapter::Hardware ? "Hardware" : "WARP";
    const bool alpha8 = fixture.format == DXGI_FORMAT_A8_UNORM;
    if (alpha8) {
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support{fixture.format};
        check(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support)),
              "Query D3D12 A8_UNORM format support");
        constexpr auto required = D3D12_FORMAT_SUPPORT1_TEXTURE2D | D3D12_FORMAT_SUPPORT1_RENDER_TARGET;
        if ((support.Support1 & required) != required) {
            throw std::runtime_error("The selected D3D12 adapter does not support an A8_UNORM render target");
        }
    }

    ComPtr<ID3D12RootSignature> root;
    check(device->CreateRootSignature(0, signature.data(), signature.size(), IID_PPV_ARGS(root.GetAddressOf())),
          "Create the translated original root signature");
    const auto pipeline = create_pipeline(*device.Get(), root.Get(), pixel, vertex, fixture.format);
    if (paired) {
        const auto input = upload_paired_vertices(*device.Get(), true, alpha8);
        draw_and_verify(*device.Get(), root.Get(), pipeline.Get(), fixture, &input, adapter_name);
        const auto invalid_varying = upload_paired_vertices(*device.Get(), false, alpha8);
        draw_and_verify(*device.Get(), root.Get(), pipeline.Get(), fixture, &invalid_varying, adapter_name);
    } else {
        draw_and_verify(*device.Get(), root.Get(), pipeline.Get(), fixture, nullptr, adapter_name);
    }
    if (adapter == Adapter::Hardware) {
        report_debug_messages(*device.Get(), true);
        std::cout << "D3D12 GPU-based validation reported no errors\n";
    }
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
    const bool uint32 = argc >= 5 && std::string_view(argv[4]) == "--uint32";
    const bool alpha8 = argc >= 5 && std::string_view(argv[4]) == "--alpha8";
    const bool paired = argc >= 6 && (uint32 || alpha8) && std::string_view(argv[5]) == "--paired";
    const bool hardware = argc == 7 && paired && std::string_view(argv[6]) == "--hardware";
    if (argc != 4 && !(argc == 5 && uint32) && !(argc == 6 && paired) && !hardware) {
        std::cerr << "Usage: p6_d3d12_native_pixel_test <pixel.dxil> <vertex.dxil> <local_title_image>"
                     " [--uint32 [--paired [--hardware]] | --alpha8 --paired [--hardware]]\n"
                  << "       p6_d3d12_native_pixel_test --emit-vs [--uint32]\n";
        return 2;
    }
    try {
        const auto& fixture = alpha8 ? alpha8_fixture : (uint32 ? uint32_fixture : float32_fixture);
        verify(argv[1], argv[2], argv[3], fixture, paired,
               hardware ? Adapter::Hardware : Adapter::Warp);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

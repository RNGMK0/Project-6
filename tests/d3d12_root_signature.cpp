#include "project6/d3d12_root_signature.hpp"

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <array>
#include <iostream>
#include <stdexcept>

namespace {

using Microsoft::WRL::ComPtr;
using project6::rhi::DescriptorKind;
using project6::rhi::DescriptorTable;
using project6::rhi::DescriptorTableRange;
using project6::rhi::ShaderVisibility;
using project6::rhi::serialize_d3d12_descriptor_tables;
using project6::rhi::unbounded_descriptor_count;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template<class Exception>
void rejects(std::span<const DescriptorTable> tables, const char* message) {
    try {
        (void)serialize_d3d12_descriptor_tables(tables);
    } catch (const Exception&) {
        return;
    }
    throw std::runtime_error(message);
}

ComPtr<ID3D12VersionedRootSignatureDeserializer> deserialize(std::span<const std::byte> bytes) {
    ComPtr<ID3D12VersionedRootSignatureDeserializer> result;
    require(SUCCEEDED(D3D12CreateVersionedRootSignatureDeserializer(
                bytes.data(), bytes.size(), IID_PPV_ARGS(result.GetAddressOf()))),
            "D3D12 could not deserialize the generated root signature");
    require(result->GetUnconvertedRootSignatureDesc()->Version == D3D_ROOT_SIGNATURE_VERSION_1_0,
            "Unexpected root signature version");
    return result;
}

void verify_warp_signature(std::span<const std::byte> bytes) {
    ComPtr<IDXGIFactory4> factory;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12RootSignature> root;

    require(SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()))),
            "Could not create a DXGI factory");
    require(SUCCEEDED(factory->EnumWarpAdapter(IID_PPV_ARGS(adapter.GetAddressOf()))),
            "Could not select the WARP adapter");
    require(SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(device.GetAddressOf()))),
            "Could not create a WARP device");
    require(SUCCEEDED(device->CreateRootSignature(0, bytes.data(), bytes.size(),
                IID_PPV_ARGS(root.GetAddressOf()))),
            "WARP rejected the translated root signature");
}

void verify_roundtrip() {
    constexpr std::array pixel_resources{
        DescriptorTableRange{DescriptorKind::ShaderResource, 2, 3, 7, 3},
        DescriptorTableRange{DescriptorKind::ConstantBuffer, 1, 5, 9},
        DescriptorTableRange{DescriptorKind::UnorderedAccess, 3, 2, 11, 10},
    };
    constexpr std::array vertex_resources{DescriptorTableRange{DescriptorKind::ShaderResource, 2, 3, 7, 0}};
    constexpr std::array samplers{DescriptorTableRange{DescriptorKind::Sampler, 2, 4, 2, 0}};
    const std::array tables{
        DescriptorTable{pixel_resources, ShaderVisibility::Pixel},
        DescriptorTable{vertex_resources, ShaderVisibility::Vertex},
        DescriptorTable{samplers, ShaderVisibility::Pixel},
    };

    const auto bytes = serialize_d3d12_descriptor_tables(tables, true);
    const auto decoded = deserialize(bytes);
    const auto& signature = decoded->GetUnconvertedRootSignatureDesc()->Desc_1_0;
    require(signature.NumParameters == tables.size() && signature.NumStaticSamplers == 0,
            "Root signature parameter counts changed");
    require(signature.Flags == D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT,
            "Root signature input assembler flag changed");

    struct ExpectedTable {
        D3D12_SHADER_VISIBILITY visibility;
        std::span<const D3D12_DESCRIPTOR_RANGE> ranges;
    };
    constexpr std::array expected_pixel_ranges{
        D3D12_DESCRIPTOR_RANGE{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 3, 7, 3},
        D3D12_DESCRIPTOR_RANGE{D3D12_DESCRIPTOR_RANGE_TYPE_CBV, 1, 5, 9, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND},
        D3D12_DESCRIPTOR_RANGE{D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 3, 2, 11, 10},
    };
    constexpr std::array expected_vertex_ranges{D3D12_DESCRIPTOR_RANGE{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 3, 7, 0}};
    constexpr std::array expected_sampler_ranges{D3D12_DESCRIPTOR_RANGE{D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 2, 4, 2, 0}};
    const std::array expected{
        ExpectedTable{D3D12_SHADER_VISIBILITY_PIXEL, expected_pixel_ranges},
        ExpectedTable{D3D12_SHADER_VISIBILITY_VERTEX, expected_vertex_ranges},
        ExpectedTable{D3D12_SHADER_VISIBILITY_PIXEL, expected_sampler_ranges},
    };

    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& parameter = signature.pParameters[i];
        require(parameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE &&
                    parameter.ShaderVisibility == expected[i].visibility,
                "A root parameter type or shader visibility changed");
        const auto& table = parameter.DescriptorTable;
        require(table.NumDescriptorRanges == expected[i].ranges.size(), "A D3D12 descriptor range count changed");
        for (std::size_t j = 0; j < expected[i].ranges.size(); ++j) {
            const auto& actual = table.pDescriptorRanges[j];
            const auto& wanted = expected[i].ranges[j];
            require(actual.RangeType == wanted.RangeType && actual.NumDescriptors == wanted.NumDescriptors &&
                        actual.BaseShaderRegister == wanted.BaseShaderRegister &&
                        actual.RegisterSpace == wanted.RegisterSpace &&
                        actual.OffsetInDescriptorsFromTableStart == wanted.OffsetInDescriptorsFromTableStart,
                    "A D3D12 descriptor range field changed during the round trip");
        }
    }
    verify_warp_signature(bytes);
}

void verify_boundaries() {
    const auto empty = deserialize(serialize_d3d12_descriptor_tables({}));
    const auto& signature = empty->GetUnconvertedRootSignatureDesc()->Desc_1_0;
    require(signature.NumParameters == 0 && signature.Flags == D3D12_ROOT_SIGNATURE_FLAG_NONE,
            "Empty root signature shape changed");

    constexpr std::array unbounded{
        DescriptorTableRange{DescriptorKind::ShaderResource, unbounded_descriptor_count, 0, 0},
    };
    const std::array unbounded_table{DescriptorTable{unbounded}};
    const auto result = deserialize(serialize_d3d12_descriptor_tables(unbounded_table));
    const auto& table = result->GetUnconvertedRootSignatureDesc()->Desc_1_0.pParameters[0];
    require(table.ShaderVisibility == D3D12_SHADER_VISIBILITY_ALL &&
                table.DescriptorTable.pDescriptorRanges[0].NumDescriptors == unbounded_descriptor_count,
            "Unbounded range or default visibility changed");

    constexpr std::array mixed_heap{
        DescriptorTableRange{DescriptorKind::ShaderResource, 1, 0, 0},
        DescriptorTableRange{DescriptorKind::Sampler, 1, 0, 0},
    };
    constexpr std::array zero_count{DescriptorTableRange{DescriptorKind::ShaderResource, 0, 0, 0}};
    constexpr std::array register_overlap{
        DescriptorTableRange{DescriptorKind::ShaderResource, 2, 3, 7},
        DescriptorTableRange{DescriptorKind::ShaderResource, 1, 4, 7},
    };
    constexpr std::array invalid_kind{DescriptorTableRange{static_cast<DescriptorKind>(255), 1, 0, 0}};
    const std::array<DescriptorTable, D3D12_MAX_ROOT_COST + 1> too_many_tables{};
    rejects<std::invalid_argument>(std::array{DescriptorTable{}}, "Accepted a table without ranges");
    rejects<std::invalid_argument>(std::array{DescriptorTable{zero_count}}, "Accepted a range with no descriptors");
    rejects<std::invalid_argument>(std::array{DescriptorTable{mixed_heap}},
                                  "Accepted a mixed sampler and resource table");
    rejects<std::invalid_argument>(std::array{DescriptorTable{invalid_kind}}, "Accepted an unknown descriptor kind");
    rejects<std::invalid_argument>(
        std::array{DescriptorTable{unbounded, static_cast<ShaderVisibility>(255)}}, "Accepted an unknown shader stage");
    rejects<std::invalid_argument>(too_many_tables, "Accepted more than 64 table parameters");
    rejects<std::runtime_error>(std::array{DescriptorTable{register_overlap}},
                                "Accepted overlapping shader registers");
}

} // namespace

int main() {
    try {
        verify_roundtrip();
        verify_boundaries();
        std::cout << "Verified D3D12 descriptor table serialization, deserialization and WARP root signature creation\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

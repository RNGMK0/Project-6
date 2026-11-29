#include "project6/d3d12_root_signature.hpp"

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace project6::rhi {

namespace {

using Microsoft::WRL::ComPtr;

D3D12_DESCRIPTOR_RANGE_TYPE native_kind(DescriptorKind kind) {
    switch (kind) {
    case DescriptorKind::ShaderResource: return D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    case DescriptorKind::UnorderedAccess: return D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    case DescriptorKind::ConstantBuffer: return D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
    case DescriptorKind::Sampler: return D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
    }
    throw std::invalid_argument("Unknown descriptor kind");
}

D3D12_SHADER_VISIBILITY native_visibility(ShaderVisibility visibility) {
    switch (visibility) {
    case ShaderVisibility::All: return D3D12_SHADER_VISIBILITY_ALL;
    case ShaderVisibility::Vertex: return D3D12_SHADER_VISIBILITY_VERTEX;
    case ShaderVisibility::Hull: return D3D12_SHADER_VISIBILITY_HULL;
    case ShaderVisibility::Domain: return D3D12_SHADER_VISIBILITY_DOMAIN;
    case ShaderVisibility::Geometry: return D3D12_SHADER_VISIBILITY_GEOMETRY;
    case ShaderVisibility::Pixel: return D3D12_SHADER_VISIBILITY_PIXEL;
    }
    throw std::invalid_argument("Unknown shader visibility");
}

} // namespace

std::vector<std::byte> serialize_d3d12_descriptor_tables(
    std::span<const DescriptorTable> tables, bool allow_input_assembler) {
    if (tables.size() > D3D12_MAX_ROOT_COST) {
        throw std::invalid_argument("Too many descriptor tables for one D3D12 root signature");
    }

    static_assert(append_descriptor_range == D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND);
    static_assert(unbounded_descriptor_count == std::numeric_limits<UINT>::max());
    std::vector<std::vector<D3D12_DESCRIPTOR_RANGE>> native_ranges(tables.size());
    std::vector<D3D12_ROOT_PARAMETER> parameters(tables.size());
    for (std::size_t i = 0; i < tables.size(); ++i) {
        const auto& table = tables[i];
        if (table.ranges.empty() || table.ranges.size() > std::numeric_limits<UINT>::max()) {
            throw std::invalid_argument("Descriptor range count is outside D3D12 table limits");
        }
        const bool sampler_table = table.ranges.front().kind == DescriptorKind::Sampler;
        auto& ranges = native_ranges[i];
        ranges.reserve(table.ranges.size());
        for (const auto& range : table.ranges) {
            if (!range.count) {
                throw std::invalid_argument("A D3D12 descriptor range must have a nonzero count");
            }
            if ((range.kind == DescriptorKind::Sampler) != sampler_table) {
                throw std::invalid_argument("D3D12 sampler ranges require a separate descriptor table");
            }
            ranges.push_back({native_kind(range.kind), range.count, range.base_register,
                              range.register_space, range.offset});
        }
        auto& parameter = parameters[i];
        parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        parameter.DescriptorTable = {static_cast<UINT>(ranges.size()), ranges.data()};
        parameter.ShaderVisibility = native_visibility(table.visibility);
    }

    D3D12_VERSIONED_ROOT_SIGNATURE_DESC signature{};
    signature.Version = D3D_ROOT_SIGNATURE_VERSION_1_0;
    signature.Desc_1_0.NumParameters = static_cast<UINT>(parameters.size());
    signature.Desc_1_0.pParameters = parameters.data();
    signature.Desc_1_0.Flags = allow_input_assembler
        ? D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT : D3D12_ROOT_SIGNATURE_FLAG_NONE;

    ComPtr<ID3DBlob> blob;
    ComPtr<ID3DBlob> errors;
    const auto result = D3D12SerializeVersionedRootSignature(&signature, blob.GetAddressOf(), errors.GetAddressOf());
    if (FAILED(result)) {
        std::ostringstream message;
        message << "Serialize D3D12 descriptor tables failed (HRESULT 0x" << std::hex
                << static_cast<std::uint32_t>(result) << ')';
        if (errors && errors->GetBufferSize() != 0) {
            std::string_view details(static_cast<const char*>(errors->GetBufferPointer()), errors->GetBufferSize());
            if (details.back() == '\0') {
                details.remove_suffix(1);
            }
            message << '\n' << details;
        }
        throw std::runtime_error(message.str());
    }

    const auto bytes = static_cast<const std::byte*>(blob->GetBufferPointer());
    return {bytes, bytes + blob->GetBufferSize()};
}

} // namespace project6::rhi

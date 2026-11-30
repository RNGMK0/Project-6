#include "project6/priv_root_signature.hpp"

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <sstream>
#include <stdexcept>
#include <string_view>

namespace project6::rhi {

std::vector<std::byte> serialize_d3d12_priv_direct_root_signature(std::span<const std::byte> payload) {
    using inspection::PrivDirectParameterKind;
    using Microsoft::WRL::ComPtr;

    const auto signature = inspection::decode_priv_direct_root_signature(payload);
    std::vector<D3D12_ROOT_PARAMETER1> native_parameters;
    native_parameters.reserve(signature.parameters.size());
    for (const auto& parameter : signature.parameters) {
        D3D12_ROOT_PARAMETER1 native{};
        native.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        switch (parameter.kind) {
        case PrivDirectParameterKind::Constants32:
            native.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            native.Constants = {parameter.shader_register, parameter.register_space, parameter.constant_count};
            break;
        case PrivDirectParameterKind::ShaderResource:
        case PrivDirectParameterKind::UnorderedAccess:
            native.ParameterType = parameter.kind == PrivDirectParameterKind::ShaderResource
                ? D3D12_ROOT_PARAMETER_TYPE_SRV : D3D12_ROOT_PARAMETER_TYPE_UAV;
            native.Descriptor = {parameter.shader_register, parameter.register_space, D3D12_ROOT_DESCRIPTOR_FLAG_NONE};
            break;
        }
        native_parameters.push_back(native);
    }

    D3D12_VERSIONED_ROOT_SIGNATURE_DESC native_signature{};
    native_signature.Version = D3D_ROOT_SIGNATURE_VERSION_1_1;
    native_signature.Desc_1_1.NumParameters = static_cast<UINT>(native_parameters.size());
    native_signature.Desc_1_1.pParameters = native_parameters.data();
    native_signature.Desc_1_1.Flags = signature.allow_input_assembler
        ? D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT : D3D12_ROOT_SIGNATURE_FLAG_NONE;

    ComPtr<ID3DBlob> root;
    ComPtr<ID3DBlob> errors;
    const auto result = D3D12SerializeVersionedRootSignature(&native_signature, root.GetAddressOf(), errors.GetAddressOf());
    if (FAILED(result)) {
        std::ostringstream message;
        message << "Serialize compact PRIV root signature failed (HRESULT 0x" << std::hex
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

    const auto* bytes = static_cast<const std::byte*>(root->GetBufferPointer());
    return {bytes, bytes + root->GetBufferSize()};
}

} // namespace project6::rhi

#include "project6/priv_root_signature.hpp"

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <array>
#include <iostream>
#include <stdexcept>

namespace {

using Microsoft::WRL::ComPtr;
using project6::rhi::serialize_d3d12_priv_direct_root_signature;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void verify_roundtrip() {
    // One SRV (t0, space3), four constants (b7, space0), one UAV (u9, space2).
    constexpr std::array payload{
        std::byte{0xdc}, std::byte{0xe2}, std::byte{3}, std::byte{1},
        std::byte{0}, std::byte{0x59}, std::byte{0x61}, std::byte{0},
        std::byte{0x32}, std::byte{0}, std::byte{0x91}, std::byte{3},
        std::byte{0x63}, std::byte{2}, std::byte{0}, std::byte{0},
    };
    const auto serialized = serialize_d3d12_priv_direct_root_signature(payload);
    ComPtr<ID3D12VersionedRootSignatureDeserializer> decoded;
    require(SUCCEEDED(D3D12CreateVersionedRootSignatureDeserializer(serialized.data(), serialized.size(),
                IID_PPV_ARGS(decoded.GetAddressOf()))), "D3D12 could not deserialize the translated compact signature");
    const auto* native = decoded->GetUnconvertedRootSignatureDesc();
    require(native->Version == D3D_ROOT_SIGNATURE_VERSION_1_1, "PC root signature version differs from the title decoder");
    const auto& desc = native->Desc_1_1;
    require(desc.Flags == D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT &&
                desc.NumParameters == 3 && desc.NumStaticSamplers == 0,
            "Translated signature flags or counts changed");

    const auto& srv = desc.pParameters[0];
    const auto& constants = desc.pParameters[1];
    const auto& uav = desc.pParameters[2];
    require(srv.ParameterType == D3D12_ROOT_PARAMETER_TYPE_SRV &&
                srv.ShaderVisibility == D3D12_SHADER_VISIBILITY_ALL && srv.Descriptor.ShaderRegister == 0 &&
                srv.Descriptor.RegisterSpace == 3 && srv.Descriptor.Flags == D3D12_ROOT_DESCRIPTOR_FLAG_NONE,
            "Translated SRV type, space, register, flags, or visibility changed");
    require(constants.ParameterType == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS &&
                constants.ShaderVisibility == D3D12_SHADER_VISIBILITY_ALL && constants.Constants.ShaderRegister == 7 &&
                constants.Constants.RegisterSpace == 0 && constants.Constants.Num32BitValues == 4,
            "Translated root constants type, space, register, count, or visibility changed");
    require(uav.ParameterType == D3D12_ROOT_PARAMETER_TYPE_UAV &&
                uav.ShaderVisibility == D3D12_SHADER_VISIBILITY_ALL && uav.Descriptor.ShaderRegister == 9 &&
                uav.Descriptor.RegisterSpace == 2 && uav.Descriptor.Flags == D3D12_ROOT_DESCRIPTOR_FLAG_NONE,
            "Translated UAV type, space, register, flags, or visibility changed");
}

} // namespace

int main() {
    try {
        verify_roundtrip();
        std::cout << "Verified compact PRIV translation through desktop D3D12 root signature 1.1 serialization\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

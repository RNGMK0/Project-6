#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace project6::inspection {

enum class PrivDirectParameterKind {
    Constants32,
    ShaderResource,
    UnorderedAccess,
};

struct PrivDirectRootParameter {
    PrivDirectParameterKind kind;
    std::uint32_t shader_register;
    std::uint32_t register_space;
    std::uint32_t constant_count = 0;

    bool operator==(const PrivDirectRootParameter&) const = default;
};

struct PrivDirectRootSignature {
    bool allow_input_assembler;
    std::vector<PrivDirectRootParameter> parameters;
};

// Takes the chunk payload beginning with DC E2. Throws std::invalid_argument
// for malformed input or outside the direct-parameter subset. Visibility is
// ALL, descriptor flags are zero, and the only supported root flag enables IA.
[[nodiscard]] PrivDirectRootSignature decode_priv_direct_root_signature(std::span<const std::byte> payload);

} // namespace project6::inspection

namespace project6::rhi {

// Windows backend. Translate a supported compact PRIV payload to a serialized
// desktop D3D12 root signature version 1.1.
[[nodiscard]] std::vector<std::byte> serialize_d3d12_priv_direct_root_signature(std::span<const std::byte> payload);

} // namespace project6::rhi

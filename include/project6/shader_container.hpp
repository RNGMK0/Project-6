#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace project6::inspection {

enum class ShaderProgramEncoding {
    LegacyTokens,
    Dxil,
};

struct DxilBitcodeMetadata {
    std::uint8_t major_version;
    std::uint8_t minor_version;
    std::uint32_t size_bytes;
};

struct ShaderProgramMetadata {
    ShaderProgramEncoding encoding;
    std::uint16_t shader_kind;
    std::uint8_t shader_model_major;
    std::uint8_t shader_model_minor;
    std::optional<DxilBitcodeMetadata> dxil;
};

struct ShaderContainerPart {
    std::array<char, 4> fourcc;
    std::uint32_t header_offset;
    std::uint32_t size_bytes;
    std::optional<ShaderProgramMetadata> program;
};

struct ShaderContainerInventory {
    std::uint16_t major_version;
    std::uint16_t minor_version;
    std::uint32_t size_bytes;
    std::vector<ShaderContainerPart> parts;
};

// Expects exactly one DXBC 1.0 container. Reports metadata in part-table order.
// Malformed containers throw std::runtime_error. The digest and instruction
// streams are outside the scope of this inventory.
ShaderContainerInventory inventory_shader_container(std::span<const std::byte> file);

} // namespace project6::inspection

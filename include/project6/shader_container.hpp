#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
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

struct XboxDxilExtensionMetadata {
    bool has_xdat = false;
    bool has_xbop = false;
    std::vector<std::uint32_t> xdat_entry_kinds;
    std::optional<std::uint64_t> xbch_unpacked_bytes;
};

struct ShaderProgramMetadata {
    ShaderProgramEncoding encoding;
    std::uint16_t shader_kind;
    std::uint8_t shader_model_major;
    std::uint8_t shader_model_minor;
    std::optional<DxilBitcodeMetadata> dxil;
    std::optional<XboxDxilExtensionMetadata> xbox = std::nullopt;
};

struct RootParameterSummary {
    std::uint32_t parameter_type = 0;
    std::uint32_t shader_visibility = 0;
    std::uint32_t shader_register = 0;
    std::uint32_t register_space = 0;
    std::uint32_t descriptor_count = 0;
    std::vector<std::uint32_t> range_types;
};

struct RootSignatureMetadata {
    std::uint32_t version = 0;
    std::uint32_t flags = 0;
    std::uint32_t static_sampler_count = 0;
    std::vector<RootParameterSummary> parameters;
};

struct SignatureMetadata {
    std::uint32_t element_count = 0;
};

struct PsvBindingSummary {
    std::uint32_t resource_type = 0;
    std::uint32_t space = 0;
    std::uint32_t lower_bound = 0;
    std::uint32_t upper_bound = 0;
    std::uint32_t resource_kind = 0;
};

struct PipelineStateValidationMetadata {
    std::uint32_t runtime_info_size = 0;
    std::uint8_t shader_stage = 0;
    std::uint32_t min_wave_lanes = 0;
    std::uint32_t max_wave_lanes = 0;
    std::array<std::uint32_t, 3> compute_threads{0, 0, 0};
    std::vector<PsvBindingSummary> bindings;
};

struct FspxMetadata {
    std::uint32_t version = 0;
    std::uint32_t entry_count = 0;
    std::uint32_t code_bytes = 0;
};

struct ShaderContainerPart {
    std::array<char, 4> fourcc;
    std::uint32_t header_offset;
    std::uint32_t size_bytes;
    std::optional<ShaderProgramMetadata> program;
    std::optional<RootSignatureMetadata> root_signature = std::nullopt;
    std::optional<SignatureMetadata> signature = std::nullopt;
    std::optional<PipelineStateValidationMetadata> psv = std::nullopt;
    std::optional<FspxMetadata> fspx = std::nullopt;
};

struct ShaderContainerInventory {
    std::uint16_t major_version;
    std::uint16_t minor_version;
    std::uint32_t size_bytes;
    std::vector<ShaderContainerPart> parts;
};

struct Sgd5EnvelopeRecord {
    std::size_t marker_offset = 0;
    std::uint8_t kind = 0;
    std::size_t packed_payload_offset = 0;
    std::uint32_t packed_payload_bytes = 0;
    std::uint32_t unpacked_size_bytes = 0;
    std::string name;
};

// Expects exactly one DXBC 1.0 container. Reports metadata in part-table order.
// Malformed containers throw std::runtime_error. The digest and instruction
// streams are outside the scope of this inventory.
ShaderContainerInventory inventory_shader_container(std::span<const std::byte> file);

// Scans a RAGE SGD5 / shader container envelope stream for 0x000DDCE7 deflate records.
// Does not decompress payloads (host shader compiler inspection only).
std::vector<Sgd5EnvelopeRecord> scan_sgd5_envelopes(std::span<const std::byte> data);

} // namespace project6::inspection

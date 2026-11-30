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
    bool has_llvm_bitcode_magic = false;
};

struct XboxNativeBlobRange {
    std::uint32_t part_offset;
    std::uint32_t bytes;
};

struct XboxDxilExtensionMetadata {
    bool has_xdat = false;
    bool has_xbop = false;
    std::vector<std::uint32_t> xdat_entry_kinds;
    std::optional<std::uint64_t> xbch_unpacked_bytes;
    std::optional<XboxNativeBlobRange> xbch_range;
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

struct PrivRootSignatureMetadata {
    std::uint8_t parameter_count = 0;
    std::uint16_t flags = 0;
    std::uint32_t cache_hash_key = 0;
    std::uint8_t static_sampler_count = 0;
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
    std::optional<PrivRootSignatureMetadata> priv_root_signature = std::nullopt;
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

enum class FssmHwStage : std::uint8_t {
    Ls = 0,
    Hs = 1,
    Es = 2,
    Gs = 3,
    Vs = 4,
    Ps = 5,
    Ms = 6,
    Cs = 7,
};

struct FssmStageSummary {
    FssmHwStage stage = FssmHwStage::Vs;
    bool wave64 = true;
    std::uint16_t vgpr_count = 0;
    std::uint32_t layout_param_count = 0;
    std::uint32_t used_resource_count = 0;
    std::uint64_t code_size_bytes = 0;
};

struct FssmInventory {
    std::uint32_t version = 0;
    std::uint64_t payload_size_bytes = 0;
    std::vector<FssmStageSummary> stages;
};

struct FssmNativeStage {
    FssmStageSummary metadata;
    std::vector<std::byte> code;
};

// Expects exactly one DXBC 1.0 container. Reports metadata in part-table order.
// Malformed containers throw std::runtime_error.
ShaderContainerInventory inventory_shader_container(std::span<const std::byte> file);

// Scans a RAGE SGD5 / shader container envelope stream for 0x000DDCE7 deflate records.
std::vector<Sgd5EnvelopeRecord> scan_sgd5_envelopes(std::span<const std::byte> data);

// Inflates a raw RFC 1951 deflate stream to an exact byte length. Throws on corruption.
std::vector<std::byte> inflate_raw_deflate(std::span<const std::byte> stream, std::size_t expected_size);

// Inflates a standard zlib stream (CMF/FLG + deflate + Adler-32) to an exact byte length.
std::vector<std::byte> inflate_zlib_stream(std::span<const std::byte> stream, std::size_t expected_size);

// Unpacks one SGD5 record payload using RAGE raw-deflate framing.
std::vector<std::byte> unpack_sgd5_record(std::span<const std::byte> archive_bytes,
                                          const Sgd5EnvelopeRecord& record);

// Unpacks a runtime 0xDCE7 shader header (`0x000D_DCE7` deflate or `0x0003_DCE7` raw copy).
std::vector<std::byte> unpack_dce7_shader_blob(std::span<const std::byte> blob);

// Unpacks an XBCH zlib-compressed native FSSM blob and extracts active hardware stage metadata.
FssmInventory unpack_xbch_fssm(std::span<const std::byte> xbch_blob);

// Follows the bounded XDAT kind-0xD entry in one DXIL part and returns native stage code.
// For a desktop program without XBCH, returns an empty vector.
std::vector<FssmNativeStage> extract_xdat_fssm_stages(std::span<const std::byte> dxil_part);

} // namespace project6::inspection

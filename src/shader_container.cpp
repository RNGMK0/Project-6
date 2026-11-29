#include "project6/shader_container.hpp"

#include <algorithm>
#include <stdexcept>

namespace project6::inspection {

namespace {

constexpr std::size_t container_header_bytes = 32;
constexpr std::size_t part_header_bytes = 8;
constexpr std::size_t word_bytes = 4;
constexpr std::uint32_t max_container_bytes = 0x80000000u;
constexpr std::uint32_t max_inventory_parts = 65536;
constexpr std::uint32_t max_xdat_entries = 64;
constexpr std::uint32_t max_psv_bindings = 4096;
constexpr std::uint32_t max_root_parameters = 64;
constexpr std::uint32_t sgd5_marker = 0x000DDCE7u;

constexpr std::array dxbc{'D', 'X', 'B', 'C'};
constexpr std::array dxil{'D', 'X', 'I', 'L'};
constexpr std::array shdr{'S', 'H', 'D', 'R'};
constexpr std::array shex{'S', 'H', 'E', 'X'};
constexpr std::array rts0{'R', 'T', 'S', '0'};
constexpr std::array psv0{'P', 'S', 'V', '0'};
constexpr std::array isg1{'I', 'S', 'G', '1'};
constexpr std::array osg1{'O', 'S', 'G', '1'};
constexpr std::array psg1{'P', 'S', 'G', '1'};
constexpr std::array fspx{'F', 'S', 'P', 'X'};
constexpr std::array xdat_magic{'X', 'D', 'A', 'T'};
constexpr std::array xbch_magic{'X', 'B', 'C', 'H'};
constexpr std::array xbop_magic{'x', 'b', 'o', 'p'};

std::uint32_t read_word(std::span<const std::byte> bytes, std::size_t offset) {
    std::uint32_t result = 0;
    for (std::size_t i = 0; i < word_bytes; ++i) {
        result |= std::to_integer<std::uint32_t>(bytes[offset + i]) << (i * 8);
    }
    return result;
}

std::uint64_t read_qword(std::span<const std::byte> bytes, std::size_t offset) {
    return static_cast<std::uint64_t>(read_word(bytes, offset)) |
           (static_cast<std::uint64_t>(read_word(bytes, offset + word_bytes)) << 32U);
}

std::array<char, 4> read_fourcc(std::span<const std::byte> bytes, std::size_t offset) {
    return {
        std::to_integer<char>(bytes[offset]),
        std::to_integer<char>(bytes[offset + 1]),
        std::to_integer<char>(bytes[offset + 2]),
        std::to_integer<char>(bytes[offset + 3]),
    };
}

bool contains_fourcc(std::span<const std::byte> bytes, std::array<char, 4> marker) {
    if (bytes.size() < marker.size()) {
        return false;
    }
    for (std::size_t i = 0; i + marker.size() <= bytes.size(); ++i) {
        if (read_fourcc(bytes, i) == marker) {
            return true;
        }
    }
    return false;
}

ShaderProgramMetadata program_version(std::uint32_t token, ShaderProgramEncoding encoding) {
    return {encoding,
            static_cast<std::uint16_t>(token >> 16),
            static_cast<std::uint8_t>((token >> 4) & 0xf),
            static_cast<std::uint8_t>(token & 0xf),
            std::nullopt,
            std::nullopt};
}

ShaderProgramMetadata legacy_program(std::span<const std::byte> body) {
    constexpr std::size_t header = 2 * word_bytes;
    if (body.size() < header || body.size() % word_bytes != 0 ||
        read_word(body, word_bytes) != body.size() / word_bytes) {
        throw std::runtime_error("Invalid legacy shader program size");
    }
    return program_version(read_word(body, 0), ShaderProgramEncoding::LegacyTokens);
}

std::optional<XboxDxilExtensionMetadata> parse_xbox_dxil_extensions(std::span<const std::byte> program_span,
                                                                    std::size_t bitcode_start,
                                                                    std::size_t bitcode_size) {
    XboxDxilExtensionMetadata meta;
    bool any = false;
    constexpr std::size_t xdat_offset = 0x18;
    if (bitcode_start >= xdat_offset + 12 &&
        read_fourcc(program_span, xdat_offset) == xdat_magic) {
        const std::uint32_t count = read_word(program_span, xdat_offset + 4);
        if (count <= max_xdat_entries &&
            xdat_offset + 12 + static_cast<std::size_t>(count) * 12 <= program_span.size()) {
            meta.has_xdat = true;
            any = true;
            meta.xdat_entry_kinds.reserve(count);
            for (std::uint32_t i = 0; i < count; ++i) {
                const std::size_t rec = xdat_offset + 12 + static_cast<std::size_t>(i) * 12;
                const std::uint32_t kind = read_word(program_span, rec);
                const std::uint32_t blob_off = read_word(program_span, rec + 4);
                const std::uint32_t blob_size = read_word(program_span, rec + 8);
                meta.xdat_entry_kinds.push_back(kind);
                if (blob_off <= program_span.size() && blob_size <= program_span.size() - blob_off) {
                    const auto blob = program_span.subspan(blob_off, blob_size);
                    if (kind == 0x0au && blob.size() >= 4 && read_fourcc(blob, 0) == xbop_magic) {
                        meta.has_xbop = true;
                    }
                    if (kind == 0x0du && blob.size() >= 0x18u && read_fourcc(blob, 0) == xbch_magic) {
                        meta.xbch_unpacked_bytes = read_qword(blob, 16);
                    }
                }
            }
        }
    }
    const std::size_t trailer_start = bitcode_start + bitcode_size;
    if (trailer_start < program_span.size() && !meta.has_xbop) {
        if (contains_fourcc(program_span.subspan(trailer_start), xbop_magic)) {
            meta.has_xbop = true;
            any = true;
        }
    }
    if (!any) {
        return std::nullopt;
    }
    return meta;
}

ShaderProgramMetadata dxil_program(std::span<const std::byte> body) {
    constexpr std::size_t bitcode_header_offset = 2 * word_bytes;
    constexpr std::size_t bitcode_header_bytes = 4 * word_bytes;
    constexpr std::size_t header = bitcode_header_offset + bitcode_header_bytes;
    if (body.size() < header) {
        throw std::runtime_error("Truncated DXIL program header");
    }
    const auto words = read_word(body, word_bytes);
    if (words < header / word_bytes || words > body.size() / word_bytes) {
        throw std::runtime_error("Invalid DXIL program size");
    }
    if (read_fourcc(body, bitcode_header_offset) != dxil) {
        throw std::runtime_error("Invalid DXIL program magic");
    }

    // The bitcode offset is relative to the DXIL magic, not the part or file.
    const auto available = static_cast<std::size_t>(words) * word_bytes - bitcode_header_offset;
    const auto offset = read_word(body, bitcode_header_offset + 2 * word_bytes);
    const auto size = read_word(body, bitcode_header_offset + 3 * word_bytes);
    if (offset < bitcode_header_bytes || offset > available || size == 0 || size > available - offset) {
        throw std::runtime_error("DXIL bitcode range lies outside the program");
    }

    auto result = program_version(read_word(body, 0), ShaderProgramEncoding::Dxil);
    const auto version = read_word(body, bitcode_header_offset + word_bytes);
    result.dxil = DxilBitcodeMetadata{static_cast<std::uint8_t>((version >> 8) & 0xff),
                                     static_cast<std::uint8_t>(version & 0xff), size};
    result.xbox = parse_xbox_dxil_extensions(
        body.first(static_cast<std::size_t>(words) * word_bytes),
        bitcode_header_offset + offset,
        size);
    return result;
}

std::optional<RootSignatureMetadata> parse_root_signature(std::span<const std::byte> body) {
    if (body.size() < 24) {
        return std::nullopt;
    }
    RootSignatureMetadata rs;
    rs.version = read_word(body, 0);
    if (rs.version < 1 || rs.version > 3) {
        return std::nullopt;
    }
    const std::uint32_t param_count = read_word(body, 4);
    const std::uint32_t param_offset = read_word(body, 8);
    rs.static_sampler_count = read_word(body, 12);
    const std::uint32_t sampler_offset = read_word(body, 16);
    rs.flags = read_word(body, 20);
    if (param_count > max_root_parameters || param_offset > body.size() ||
        static_cast<std::size_t>(param_count) * 12 > body.size() - param_offset) {
        return std::nullopt;
    }
    if (sampler_offset > body.size() ||
        static_cast<std::size_t>(rs.static_sampler_count) * 52 > body.size() - sampler_offset) {
        return std::nullopt;
    }

    rs.parameters.reserve(param_count);
    const std::size_t range_stride = (rs.version >= 2) ? 24 : 20;
    for (std::uint32_t i = 0; i < param_count; ++i) {
        const std::size_t entry = param_offset + static_cast<std::size_t>(i) * 12;
        RootParameterSummary param;
        param.parameter_type = read_word(body, entry);
        param.shader_visibility = read_word(body, entry + 4);
        const std::uint32_t payload_offset = read_word(body, entry + 8);
        if (param.parameter_type == 0) {
            if (payload_offset + 8 <= body.size()) {
                const std::uint32_t num_ranges = read_word(body, payload_offset);
                const std::uint32_t ranges_off = read_word(body, payload_offset + 4);
                if (ranges_off <= body.size() &&
                    num_ranges <= 1024 &&
                    static_cast<std::size_t>(num_ranges) * range_stride <= body.size() - ranges_off) {
                    param.range_types.reserve(num_ranges);
                    for (std::uint32_t r = 0; r < num_ranges; ++r) {
                        const std::size_t ro = ranges_off + static_cast<std::size_t>(r) * range_stride;
                        param.range_types.push_back(read_word(body, ro));
                        param.descriptor_count += read_word(body, ro + 4);
                    }
                }
            }
        } else if (param.parameter_type == 1) {
            if (payload_offset + 12 <= body.size()) {
                param.shader_register = read_word(body, payload_offset);
                param.register_space = read_word(body, payload_offset + 4);
                param.descriptor_count = read_word(body, payload_offset + 8);
            }
        } else if (param.parameter_type <= 4) {
            if (payload_offset + 8 <= body.size()) {
                param.shader_register = read_word(body, payload_offset);
                param.register_space = read_word(body, payload_offset + 4);
                param.descriptor_count = 1;
            }
        }
        rs.parameters.push_back(std::move(param));
    }
    return rs;
}

std::optional<SignatureMetadata> parse_signature(std::span<const std::byte> body) {
    if (body.size() < 8) {
        return std::nullopt;
    }
    const std::uint32_t count = read_word(body, 0);
    const std::uint32_t offset = read_word(body, 4);
    if (offset > body.size() || count > (body.size() - offset) / 32) {
        return std::nullopt;
    }
    return SignatureMetadata{count};
}

std::optional<PipelineStateValidationMetadata> parse_psv(std::span<const std::byte> body) {
    if (body.size() < 56) {
        return std::nullopt;
    }
    const std::uint32_t rt_size = read_word(body, 0);
    if (rt_size < 48 || rt_size > body.size() - 8) {
        return std::nullopt;
    }
    PipelineStateValidationMetadata psv;
    psv.runtime_info_size = rt_size;
    psv.min_wave_lanes = read_word(body, 4 + 16);
    psv.max_wave_lanes = read_word(body, 4 + 20);
    psv.shader_stage = std::to_integer<std::uint8_t>(body[4 + 24]);
    if (psv.shader_stage == 5 || psv.shader_stage == 13 || psv.shader_stage == 14) {
        psv.compute_threads[0] = read_word(body, 4 + 36);
        psv.compute_threads[1] = read_word(body, 4 + 40);
        psv.compute_threads[2] = read_word(body, 4 + 44);
    }

    const std::size_t after_rt = 4 + static_cast<std::size_t>(rt_size);
    const std::uint32_t res_count = read_word(body, after_rt);
    if (res_count > 0) {
        if (res_count > max_psv_bindings || after_rt + 8 > body.size()) {
            return std::nullopt;
        }
        const std::uint32_t stride = read_word(body, after_rt + 4);
        if (stride < 24 || stride > 64 ||
            static_cast<std::size_t>(res_count) * stride > body.size() - (after_rt + 8)) {
            return std::nullopt;
        }
        psv.bindings.reserve(res_count);
        for (std::uint32_t i = 0; i < res_count; ++i) {
            const std::size_t row = after_rt + 8 + static_cast<std::size_t>(i) * stride;
            psv.bindings.push_back(PsvBindingSummary{
                read_word(body, row),
                read_word(body, row + 4),
                read_word(body, row + 8),
                read_word(body, row + 12),
                read_word(body, row + 16),
            });
        }
    }
    return psv;
}

std::optional<FspxMetadata> parse_fspx(std::span<const std::byte> body) {
    if (body.size() < 16 || read_fourcc(body, 0) != fspx) {
        return std::nullopt;
    }
    const std::uint32_t version = read_word(body, 4);
    const std::uint32_t count = read_word(body, 8);
    if (count > max_xdat_entries || 16 + static_cast<std::size_t>(count) * 16 > body.size()) {
        return std::nullopt;
    }
    FspxMetadata out{version, count, 0};
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::size_t rec = 16 + static_cast<std::size_t>(i) * 16;
        if (read_word(body, rec) == 6u) {
            out.code_bytes = read_word(body, rec + 8);
        }
    }
    return out;
}

} // namespace

ShaderContainerInventory inventory_shader_container(std::span<const std::byte> file) {
    if (file.size() < container_header_bytes) {
        throw std::runtime_error("Truncated DirectX container header");
    }
    if (read_fourcc(file, 0) != dxbc) {
        throw std::runtime_error("Expected DXBC container magic");
    }

    const auto version = read_word(file, 20);
    const auto major = static_cast<std::uint16_t>(version & 0xffff);
    const auto minor = static_cast<std::uint16_t>(version >> 16);
    if (major != 1 || minor != 0) {
        throw std::runtime_error("Unsupported DirectX container version");
    }

    const auto size = read_word(file, 24);
    if (size != file.size() || size > max_container_bytes) {
        throw std::runtime_error("Invalid DirectX container extent");
    }
    const auto count = read_word(file, 28);
    if (count > (size - container_header_bytes) / (word_bytes + part_header_bytes)) {
        throw std::runtime_error("DirectX container part count exceeds its extent");
    }
    if (count > max_inventory_parts) {
        throw std::runtime_error("DirectX container part count exceeds the inventory limit");
    }

    const auto table_end = container_header_bytes + count * word_bytes;
    ShaderContainerInventory result{major, minor, size, {}};
    result.parts.reserve(count);
    std::vector<std::size_t> ordered;
    ordered.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        const auto offset = read_word(file, container_header_bytes + i * word_bytes);
        if (offset < table_end || offset > size - part_header_bytes) {
            throw std::runtime_error("DirectX container part starts outside its payload");
        }
        const auto body_size = read_word(file, offset + word_bytes);
        if (body_size > size - offset - part_header_bytes) {
            throw std::runtime_error("DirectX container part exceeds its extent");
        }
        result.parts.push_back({read_fourcc(file, offset), offset, body_size, std::nullopt});
        ordered.push_back(i);
    }

    std::ranges::sort(ordered, {}, [&result](std::size_t i) { return result.parts[i].header_offset; });
    auto previous_end = table_end;
    for (const auto i : ordered) {
        const auto& part = result.parts[i];
        if (part.header_offset < previous_end) {
            throw std::runtime_error("Overlapping DirectX container parts");
        }
        previous_end = part.header_offset + part_header_bytes + part.size_bytes;
    }
    for (auto& part : result.parts) {
        const auto body = file.subspan(part.header_offset + part_header_bytes, part.size_bytes);
        if (part.fourcc == dxil) {
            part.program = dxil_program(body);
        } else if (part.fourcc == shdr || part.fourcc == shex) {
            part.program = legacy_program(body);
        } else if (part.fourcc == rts0) {
            part.root_signature = parse_root_signature(body);
        } else if (part.fourcc == psv0) {
            part.psv = parse_psv(body);
        } else if (part.fourcc == isg1 || part.fourcc == osg1 || part.fourcc == psg1) {
            part.signature = parse_signature(body);
        } else if (part.fourcc == fspx) {
            part.fspx = parse_fspx(body);
        }
    }
    return result;
}

std::vector<Sgd5EnvelopeRecord> scan_sgd5_envelopes(std::span<const std::byte> data) {
    std::vector<Sgd5EnvelopeRecord> records;
    if (data.size() < 16) {
        return records;
    }
    for (std::size_t at = 6; at + 12 <= data.size(); ++at) {
        if (read_word(data, at) != sgd5_marker) {
            continue;
        }
        const std::uint32_t n = read_word(data, at - 4);
        const std::uint32_t n2 = read_word(data, at + 4);
        const std::uint32_t unpacked = read_word(data, at + 8);
        if (n != n2 || n < 12 || unpacked > (64u << 20u) || at + n > data.size()) {
            continue;
        }
        Sgd5EnvelopeRecord rec;
        rec.marker_offset = at;
        rec.kind = std::to_integer<std::uint8_t>(data[at - 5]);
        rec.packed_payload_offset = at + 12;
        rec.packed_payload_bytes = n - 12;
        rec.unpacked_size_bytes = unpacked;

        const std::size_t nul = at - 6;
        if (data[nul] == std::byte{0}) {
            std::size_t start = nul;
            while (start > 0) {
                const auto ch = std::to_integer<unsigned char>(data[start - 1]);
                if (ch < 0x21u || ch > 0x7eu) {
                    break;
                }
                --start;
            }
            const std::size_t floor = (start > 0) ? (start - 1) : 0;
            for (std::size_t len_pos = floor; len_pos < nul; ++len_pos) {
                if (std::to_integer<std::size_t>(data[len_pos]) == nul - len_pos) {
                    rec.name.reserve(nul - len_pos - 1);
                    for (std::size_t c = len_pos + 1; c < nul; ++c) {
                        rec.name.push_back(std::to_integer<char>(data[c]));
                    }
                    break;
                }
            }
        }
        records.push_back(std::move(rec));
    }
    return records;
}

} // namespace project6::inspection

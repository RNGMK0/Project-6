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
constexpr std::size_t max_xbch_unpacked_bytes = 16u << 20u;

constexpr std::array dxbc{'D', 'X', 'B', 'C'};
constexpr std::array dxil{'D', 'X', 'I', 'L'};
constexpr std::array shdr{'S', 'H', 'D', 'R'};
constexpr std::array shex{'S', 'H', 'E', 'X'};
constexpr std::array rts0{'R', 'T', 'S', '0'};
constexpr std::array priv{'P', 'R', 'I', 'V'};
constexpr std::array psv0{'P', 'S', 'V', '0'};
constexpr std::array isg1{'I', 'S', 'G', '1'};
constexpr std::array osg1{'O', 'S', 'G', '1'};
constexpr std::array psg1{'P', 'S', 'G', '1'};
constexpr std::array fspx{'F', 'S', 'P', 'X'};
constexpr std::array fssm_magic{'F', 'S', 'S', 'M'};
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

std::uint16_t read_half_le(std::span<const std::byte> bytes, std::size_t offset) {
    return static_cast<std::uint16_t>(std::to_integer<std::uint16_t>(bytes[offset]) |
                                      (std::to_integer<std::uint16_t>(bytes[offset + 1]) << 8U));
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

// --- RFC 1951 raw deflate + zlib decompressor (zero third-party dependencies) ---

struct BitReader {
    std::span<const std::byte> data;
    std::size_t byte_pos = 0;
    std::uint32_t bit_buf = 0;
    std::uint32_t bit_cnt = 0;

    void fill(std::uint32_t need) {
        while (bit_cnt < need) {
            if (byte_pos >= data.size()) {
                throw std::runtime_error("Truncated deflate bitstream");
            }
            bit_buf |= std::to_integer<std::uint32_t>(data[byte_pos++]) << bit_cnt;
            bit_cnt += 8U;
        }
    }

    std::uint32_t read_bits(std::uint32_t count) {
        if (count == 0U) {
            return 0U;
        }
        fill(count);
        const std::uint32_t val = bit_buf & ((1U << count) - 1U);
        bit_buf >>= count;
        bit_cnt -= count;
        return val;
    }

    void align_to_byte() noexcept {
        const std::uint32_t drop = bit_cnt & 7U;
        bit_buf >>= drop;
        bit_cnt -= drop;
    }

    std::size_t unaligned_byte_offset() const noexcept {
        return byte_pos - (bit_cnt / 8U);
    }

    std::uint16_t read_aligned_u16() {
        align_to_byte();
        const std::size_t pos = unaligned_byte_offset();
        if (pos + 2U > data.size()) {
            throw std::runtime_error("Truncated stored deflate block");
        }
        const std::uint16_t v = static_cast<std::uint16_t>(
            std::to_integer<std::uint16_t>(data[pos]) |
            (std::to_integer<std::uint16_t>(data[pos + 1]) << 8U));
        byte_pos = pos + 2U;
        bit_buf = 0U;
        bit_cnt = 0U;
        return v;
    }
};

struct HuffmanTree {
    static constexpr std::size_t kMaxBits = 15U;
    static constexpr std::size_t kMaxSyms = 320U;
    std::array<std::uint16_t, kMaxBits + 1U> counts{};
    std::array<std::uint16_t, kMaxSyms> symbols{};

    void build(std::span<const std::uint8_t> lengths) {
        if (lengths.size() > kMaxSyms) {
            throw std::runtime_error("Huffman alphabet exceeds limit");
        }
        counts.fill(0U);
        for (const std::uint8_t len : lengths) {
            if (len > kMaxBits) {
                throw std::runtime_error("Invalid Huffman code length");
            }
            ++counts[len];
        }
        if (counts[0] == lengths.size()) {
            return;
        }
        std::array<std::uint16_t, kMaxBits + 1U> offs{};
        int left = 1;
        std::uint16_t sum = 0U;
        for (std::size_t bits = 1; bits <= kMaxBits; ++bits) {
            offs[bits] = sum;
            sum = static_cast<std::uint16_t>(sum + counts[bits]);
            left = (left << 1) - counts[bits];
            if (left < 0) {
                throw std::runtime_error("Over-subscribed Huffman tree");
            }
        }
        for (std::size_t sym = 0; sym < lengths.size(); ++sym) {
            const std::uint8_t len = lengths[sym];
            if (len != 0U) {
                symbols[offs[len]++] = static_cast<std::uint16_t>(sym);
            }
        }
    }

    std::uint16_t decode(BitReader& br) const {
        int code = 0;
        int first = 0;
        int index = 0;
        for (std::size_t len = 1; len <= kMaxBits; ++len) {
            code |= static_cast<int>(br.read_bits(1U));
            const int count = counts[len];
            if (code - count < first) {
                return symbols[static_cast<std::size_t>(index + (code - first))];
            }
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        throw std::runtime_error("Invalid Huffman symbol in deflate stream");
    }
};

void build_fixed_trees(HuffmanTree& litlen, HuffmanTree& dist) {
    std::array<std::uint8_t, 288> ll_lens{};
    for (std::size_t i = 0; i <= 143; ++i) ll_lens[i] = 8U;
    for (std::size_t i = 144; i <= 255; ++i) ll_lens[i] = 9U;
    for (std::size_t i = 256; i <= 279; ++i) ll_lens[i] = 7U;
    for (std::size_t i = 280; i <= 287; ++i) ll_lens[i] = 8U;
    litlen.build(ll_lens);

    std::array<std::uint8_t, 32> dist_lens{};
    dist_lens.fill(5U);
    dist.build(dist_lens);
}

void build_dynamic_trees(BitReader& br, HuffmanTree& litlen, HuffmanTree& dist) {
    const std::uint32_t hlit = br.read_bits(5U) + 257U;
    const std::uint32_t hdist = br.read_bits(5U) + 1U;
    const std::uint32_t hclen = br.read_bits(4U) + 4U;
    if (hlit > 286U || hdist > 30U || hclen > 19U) {
        throw std::runtime_error("Invalid dynamic Huffman header counts");
    }
    static constexpr std::array<std::uint8_t, 19> kOrder = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    std::array<std::uint8_t, 19> cl_lens{};
    for (std::uint32_t i = 0; i < hclen; ++i) {
        cl_lens[kOrder[i]] = static_cast<std::uint8_t>(br.read_bits(3U));
    }
    HuffmanTree cl_tree;
    cl_tree.build(cl_lens);

    std::vector<std::uint8_t> combined(hlit + hdist, 0U);
    std::size_t idx = 0;
    while (idx < combined.size()) {
        const std::uint16_t sym = cl_tree.decode(br);
        if (sym < 16U) {
            combined[idx++] = static_cast<std::uint8_t>(sym);
        } else {
            std::uint8_t val = 0U;
            std::uint32_t repeat = 0U;
            if (sym == 16U) {
                if (idx == 0U) {
                    throw std::runtime_error("Invalid repeat-previous Huffman code length");
                }
                val = combined[idx - 1U];
                repeat = 3U + br.read_bits(2U);
            } else if (sym == 17U) {
                repeat = 3U + br.read_bits(3U);
            } else {
                repeat = 11U + br.read_bits(7U);
            }
            if (idx + repeat > combined.size()) {
                throw std::runtime_error("Dynamic Huffman code-length table overflows");
            }
            for (std::uint32_t r = 0; r < repeat; ++r) {
                combined[idx++] = val;
            }
        }
    }
    if (combined[256] == 0U) {
        throw std::runtime_error("Dynamic Huffman tree missing end-of-block symbol");
    }
    litlen.build(std::span<const std::uint8_t>(combined).first(hlit));
    dist.build(std::span<const std::uint8_t>(combined).subspan(hlit, hdist));
}

void decode_huffman_block(BitReader& br, const HuffmanTree& litlen, const HuffmanTree& dist,
                          std::vector<std::byte>& out, std::size_t expected_size) {
    static constexpr std::array<std::uint16_t, 29> kLenBase = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27,
        31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static constexpr std::array<std::uint8_t, 29> kLenExtra = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
        2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static constexpr std::array<std::uint16_t, 30> kDistBase = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
        257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static constexpr std::array<std::uint8_t, 30> kDistExtra = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
        7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

    for (;;) {
        const std::uint16_t sym = litlen.decode(br);
        if (sym < 256U) {
            if (out.size() >= expected_size) {
                throw std::runtime_error("Deflate stream exceeded expected unpacked size");
            }
            out.push_back(static_cast<std::byte>(sym));
        } else if (sym == 256U) {
            return;
        } else {
            const std::uint32_t lidx = sym - 257U;
            if (lidx >= kLenBase.size()) {
                throw std::runtime_error("Invalid length symbol in deflate stream");
            }
            const std::size_t length = kLenBase[lidx] + br.read_bits(kLenExtra[lidx]);
            const std::uint16_t dsym = dist.decode(br);
            if (dsym >= kDistBase.size()) {
                throw std::runtime_error("Invalid distance symbol in deflate stream");
            }
            const std::size_t distance = kDistBase[dsym] + br.read_bits(kDistExtra[dsym]);
            if (distance == 0U || distance > out.size()) {
                throw std::runtime_error("Deflate back-reference exceeds output history");
            }
            if (length > expected_size - out.size()) {
                throw std::runtime_error("Deflate back-reference exceeds expected unpacked size");
            }
            for (std::size_t k = 0; k < length; ++k) {
                const std::byte b = out[out.size() - distance];
                out.push_back(b);
            }
        }
    }
}

std::vector<std::byte> inflate_raw_core(std::span<const std::byte> stream,
                                        std::size_t expected_size,
                                        std::size_t& consumed_bytes) {
    if (expected_size > max_container_bytes) {
        throw std::runtime_error("Deflate target size exceeds maximum supported extent");
    }
    std::vector<std::byte> out;
    out.reserve(std::min<std::size_t>(expected_size, 4096U));
    BitReader br{stream, 0U, 0U, 0U};

    bool bfinal = false;
    while (!bfinal) {
        bfinal = (br.read_bits(1U) != 0U);
        const std::uint32_t btype = br.read_bits(2U);
        if (btype == 0U) {
            const std::uint16_t len = br.read_aligned_u16();
            const std::uint16_t nlen = br.read_aligned_u16();
            if (static_cast<std::uint16_t>(len ^ 0xFFFFU) != nlen) {
                throw std::runtime_error("Stored deflate block length check failed");
            }
            const std::size_t pos = br.unaligned_byte_offset();
            if (pos + len > stream.size() || len > expected_size - out.size()) {
                throw std::runtime_error("Stored deflate block exceeds stream or output extent");
            }
            out.insert(out.end(), stream.begin() + static_cast<std::ptrdiff_t>(pos),
                       stream.begin() + static_cast<std::ptrdiff_t>(pos + len));
            br.byte_pos = pos + len;
        } else if (btype == 1U || btype == 2U) {
            HuffmanTree litlen;
            HuffmanTree dist;
            if (btype == 1U) {
                build_fixed_trees(litlen, dist);
            } else {
                build_dynamic_trees(br, litlen, dist);
            }
            decode_huffman_block(br, litlen, dist, out, expected_size);
        } else {
            throw std::runtime_error("Reserved deflate block type encountered");
        }
    }

    br.align_to_byte();
    consumed_bytes = br.unaligned_byte_offset();
    if (out.size() != expected_size) {
        throw std::runtime_error("Deflate output size does not match declared unpacked size");
    }
    return out;
}

std::uint32_t compute_adler32(std::span<const std::byte> data) noexcept {
    constexpr std::uint32_t kMod = 65521U;
    std::uint32_t s1 = 1U;
    std::uint32_t s2 = 0U;
    for (const std::byte b : data) {
        s1 = (s1 + std::to_integer<std::uint32_t>(b)) % kMod;
        s2 = (s2 + s1) % kMod;
    }
    return (s2 << 16U) | s1;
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
        if (count > max_xdat_entries) throw std::runtime_error("XDAT entry count exceeds the supported range");
        const auto table_end = xdat_offset + 12 + static_cast<std::size_t>(count) * 12;
        if (table_end > bitcode_start) throw std::runtime_error("XDAT entry table overlaps the bitcode range");
        {
            meta.has_xdat = true;
            any = true;
            meta.xdat_entry_kinds.reserve(count);
            bool seen_xbch = false;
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
                        const bool before_bitcode = blob_off <= bitcode_start && blob_size <= bitcode_start - blob_off;
                        const bool after_bitcode = blob_off >= bitcode_start + bitcode_size;
                        if (!seen_xbch && blob_off >= table_end && (before_bitcode || after_bitcode)) {
                            meta.xbch_range = XboxNativeBlobRange{blob_off, blob_size};
                        }
                    }
                }
                if (kind == 0x0du) {
                    if (seen_xbch) meta.xbch_range.reset();
                    seen_xbch = true;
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
    const auto bitcode_start = bitcode_header_offset + offset;
    const bool has_bitcode_magic = size >= 4 && read_word(body, bitcode_start) == 0xdec04342U;
    result.dxil = DxilBitcodeMetadata{static_cast<std::uint8_t>((version >> 8) & 0xff),
                                     static_cast<std::uint8_t>(version & 0xff), size, has_bitcode_magic};
    result.xbox = parse_xbox_dxil_extensions(
        body.first(static_cast<std::size_t>(words) * word_bytes),
        bitcode_start,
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

std::optional<PrivRootSignatureMetadata> parse_priv_root_signature(std::span<const std::byte> body) {
    // Verified in `game_scarlett_master.exe` `0x0fa09f0` / `0x55ac630`:
    // +0x00..0x01: 0xDC, 0xE2; +0x02: param_count; +0x03..0x04: flags; +0x07: static_sampler_count.
    if (body.size() < 8 ||
        std::to_integer<std::uint8_t>(body[0]) != 0xDCu ||
        std::to_integer<std::uint8_t>(body[1]) != 0xE2u) {
        return std::nullopt;
    }
    PrivRootSignatureMetadata out;
    out.parameter_count = std::to_integer<std::uint8_t>(body[2]);
    out.flags = read_half_le(body, 3);
    out.cache_hash_key = read_word(body, 3);
    out.static_sampler_count = std::to_integer<std::uint8_t>(body[7]);
    return out;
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
        } else if (part.fourcc == priv) {
            part.priv_root_signature = parse_priv_root_signature(body);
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

std::vector<std::byte> inflate_raw_deflate(std::span<const std::byte> stream, std::size_t expected_size) {
    std::size_t consumed = 0U;
    return inflate_raw_core(stream, expected_size, consumed);
}

std::vector<std::byte> inflate_zlib_stream(std::span<const std::byte> stream, std::size_t expected_size) {
    if (stream.size() < 6U) {
        throw std::runtime_error("Truncated zlib stream");
    }
    const std::uint8_t cmf = std::to_integer<std::uint8_t>(stream[0]);
    const std::uint8_t flg = std::to_integer<std::uint8_t>(stream[1]);
    if ((cmf & 0x0FU) != 8U || (flg & 0x20U) != 0U ||
        ((static_cast<std::uint16_t>(cmf) * 256U + flg) % 31U) != 0U) {
        throw std::runtime_error("Invalid zlib stream header");
    }
    std::size_t consumed = 0U;
    auto out = inflate_raw_core(stream.subspan(2U, stream.size() - 6U), expected_size, consumed);
    const std::size_t adler_off = 2U + consumed;
    if (adler_off + 4U > stream.size()) {
        throw std::runtime_error("Truncated zlib Adler-32 trailer");
    }
    const std::uint32_t expected_adler =
        (std::to_integer<std::uint32_t>(stream[adler_off]) << 24U) |
        (std::to_integer<std::uint32_t>(stream[adler_off + 1U]) << 16U) |
        (std::to_integer<std::uint32_t>(stream[adler_off + 2U]) << 8U) |
        std::to_integer<std::uint32_t>(stream[adler_off + 3U]);
    if (compute_adler32(out) != expected_adler) {
        throw std::runtime_error("Zlib Adler-32 checksum mismatch");
    }
    return out;
}

std::vector<std::byte> unpack_sgd5_record(std::span<const std::byte> archive_bytes,
                                          const Sgd5EnvelopeRecord& record) {
    if (record.packed_payload_offset > archive_bytes.size() ||
        record.packed_payload_bytes > archive_bytes.size() - record.packed_payload_offset) {
        throw std::runtime_error("SGD5 packed payload lies outside archive bounds");
    }
    return inflate_raw_deflate(
        archive_bytes.subspan(record.packed_payload_offset, record.packed_payload_bytes),
        record.unpacked_size_bytes);
}

std::vector<std::byte> unpack_dce7_shader_blob(std::span<const std::byte> blob) {
    if (blob.size() < 12U || read_half_le(blob, 0U) != 0xDCE7U) {
        throw std::runtime_error("Expected 0xDCE7 runtime shader envelope");
    }
    const std::uint8_t mode = std::to_integer<std::uint8_t>(blob[2]);
    const std::uint32_t total_packed = read_word(blob, 4);
    const std::uint32_t unpacked_size = read_word(blob, 8);
    if (mode == 0x0DU) {
        if (total_packed < 12U || total_packed > blob.size()) {
            throw std::runtime_error("0xDCE7 deflate payload exceeds blob size");
        }
        return inflate_raw_deflate(blob.subspan(12U, total_packed - 12U), unpacked_size);
    }
    if (mode == 0x03U) {
        if (unpacked_size > blob.size() - 12U) {
            throw std::runtime_error("0xDCE7 uncompressed payload exceeds blob size");
        }
        return std::vector<std::byte>(blob.begin() + 12,
                                      blob.begin() + static_cast<std::ptrdiff_t>(12U + unpacked_size));
    }
    throw std::runtime_error("Unsupported 0xDCE7 shader compression mode");
}

namespace {

FssmInventory read_xbch_fssm(std::span<const std::byte> xbch_blob, std::vector<FssmNativeStage>* native) {
    if (xbch_blob.size() < 0x18U || read_fourcc(xbch_blob, 0U) != xbch_magic) {
        throw std::runtime_error("Missing XBCH magic");
    }
    if (read_word(xbch_blob, 4U) != 3U) {
        throw std::runtime_error("Unsupported XBCH version");
    }
    const std::uint64_t packed = read_qword(xbch_blob, 8U);
    const std::uint64_t unpacked = read_qword(xbch_blob, 16U);
    if (unpacked > max_xbch_unpacked_bytes || packed > xbch_blob.size() - 0x18U) {
        throw std::runtime_error("XBCH payload size out of bounds");
    }
    const auto fssm = inflate_zlib_stream(
        xbch_blob.subspan(0x18U, static_cast<std::size_t>(packed)),
        static_cast<std::size_t>(unpacked));
    if (fssm.size() < 0x18U || read_fourcc(fssm, 0U) != fssm_magic) {
        throw std::runtime_error("Missing FSSM magic after XBCH inflation");
    }
    const std::uint32_t version = read_word(fssm, 4U);
    const std::uint64_t payload_size = read_qword(fssm, 8U);
    if (version != 0x101U || payload_size != fssm.size() - 0x10U) {
        throw std::runtime_error("Invalid FSSM version or payload size");
    }
    const auto payload = std::span<const std::byte>(fssm).subspan(0x10U);
    if (payload.size() < 0x68U || read_qword(payload, 0U) != 6ULL) {
        throw std::runtime_error("Unexpected FSSM graphics slot header");
    }

    struct SlotSpec {
        FssmHwStage stage;
        std::size_t offset;
    };
    static constexpr std::array<SlotSpec, 8> kSlots = {{
        {FssmHwStage::Ls, 0x08U},
        {FssmHwStage::Hs, 0x10U},
        {FssmHwStage::Es, 0x18U},
        {FssmHwStage::Gs, 0x20U},
        {FssmHwStage::Vs, 0x28U},
        {FssmHwStage::Ps, 0x30U},
        {FssmHwStage::Ms, 0x48U},
        {FssmHwStage::Cs, 0x60U},
    }};
    static constexpr std::uint64_t kAbsentSlot = 0xDEADBEEFDEADBEEFULL;
    static constexpr std::size_t kRecordBytes = 0x54U;

    FssmInventory out{version, payload_size, {}};
    for (const auto& s : kSlots) {
        const std::uint64_t rec_off = read_qword(payload, s.offset);
        if (rec_off == kAbsentSlot) {
            continue;
        }
        if (rec_off > payload.size() || kRecordBytes > payload.size() - rec_off) {
            throw std::runtime_error("FSSM stage record out of bounds");
        }
        const auto rec = payload.subspan(static_cast<std::size_t>(rec_off), kRecordBytes);
        const std::uint64_t code_off = read_qword(rec, 0x00U);
        const std::uint64_t code_size = read_qword(rec, 0x08U);
        if (code_off > payload.size() || code_size > payload.size() - code_off) {
            throw std::runtime_error("FSSM shader code range out of bounds");
        }
        const std::uint32_t flags = read_word(rec, 0x14U);
        const std::uint32_t layout_count = read_word(rec, 0x38U);
        const std::uint32_t used_count = read_word(rec, 0x3CU);
        const std::uint16_t vgprs = static_cast<std::uint16_t>(read_word(rec, 0x50U) & 0x3FFU);
        if (vgprs > 256U) {
            throw std::runtime_error("Implausible VGPR count in FSSM record");
        }
        const FssmStageSummary stage{
            s.stage,
            (flags & (1U << 5U)) == 0U,
            vgprs,
            layout_count,
            used_count,
            code_size,
        };
        out.stages.push_back(stage);
        if (native) {
            if (code_size == 0 || code_size % word_bytes != 0) {
                throw std::runtime_error("FSSM native stage code must contain complete instruction words");
            }
            const auto bytes = payload.subspan(static_cast<std::size_t>(code_off), static_cast<std::size_t>(code_size));
            native->push_back({stage, {bytes.begin(), bytes.end()}});
        }
    }
    return out;
}

} // namespace

FssmInventory unpack_xbch_fssm(std::span<const std::byte> xbch_blob) {
    return read_xbch_fssm(xbch_blob, nullptr);
}

std::vector<FssmNativeStage> extract_xdat_fssm_stages(std::span<const std::byte> dxil_part) {
    const auto program = dxil_program(dxil_part);
    if (!program.xbox || std::ranges::find(program.xbox->xdat_entry_kinds, 0x0du) ==
                             program.xbox->xdat_entry_kinds.end()) {
        return {};
    }
    if (!program.xbox->xbch_range) {
        throw std::runtime_error("XDAT XBCH entry is invalid or ambiguous");
    }
    const auto range = *program.xbox->xbch_range;
    std::vector<FssmNativeStage> stages;
    (void)read_xbch_fssm(dxil_part.subspan(range.part_offset, range.bytes), &stages);
    return stages;
}

} // namespace project6::inspection

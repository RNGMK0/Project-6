#include "project6/priv_root_signature.hpp"

#include <algorithm>
#include <stdexcept>

namespace project6::inspection {

PrivDirectRootSignature decode_priv_direct_root_signature(std::span<const std::byte> payload) {
    constexpr std::size_t header_size = 8;
    constexpr std::size_t direct_parameter_size = 2;
    constexpr std::uint32_t max_root_dwords = 64;

    if (payload.size() < header_size || payload[0] != std::byte{0xdc} || payload[1] != std::byte{0xe2}) {
        throw std::invalid_argument("Expected a compact PRIV root signature payload");
    }
    // The exact title's decoder at RVA 0x55ac630 reads the flags as a u16.
    // The next two bytes participate in the title's cache key.
    if (payload[3] > std::byte{1} || payload[4] != std::byte{0}) {
        throw std::invalid_argument("Unsupported compact PRIV root signature flags");
    }
    if (payload[7] != std::byte{0}) {
        throw std::invalid_argument("Compact PRIV static samplers are outside the direct-parameter subset");
    }

    PrivDirectRootSignature signature{payload[3] == std::byte{1}, {}};
    const auto count = std::to_integer<std::size_t>(payload[2]);
    const auto end = header_size + direct_parameter_size * count;
    if (payload.size() < end) {
        throw std::invalid_argument("Truncated compact PRIV root parameters");
    }
    signature.parameters.reserve(count);

    std::uint32_t root_dwords = 0;
    for (std::size_t offset = header_size; offset < end; offset += direct_parameter_size) {
        const auto first = std::to_integer<std::uint32_t>(payload[offset]);
        const auto second = std::to_integer<std::uint32_t>(payload[offset + 1]);
        const auto opcode = first & 3u;
        if (opcode == 0) {
            throw std::invalid_argument("Compact PRIV descriptor tables are outside the direct-parameter subset");
        }
        if (opcode == 1) {
            const auto count_dwords = (first >> 2) & 31u;
            if (count_dwords == 0) {
                throw std::invalid_argument("Compact PRIV root constants must have a nonzero size");
            }
            signature.parameters.push_back({PrivDirectParameterKind::Constants32,
                                            (first >> 7) | (second << 1), 0, count_dwords});
            root_dwords += count_dwords;
        } else {
            if ((first & 0x0cu) != 0) {
                throw std::invalid_argument("Unsupported compact PRIV root descriptor bits");
            }
            const auto kind = opcode == 2 ? PrivDirectParameterKind::ShaderResource
                                          : PrivDirectParameterKind::UnorderedAccess;
            signature.parameters.push_back({kind, (first >> 6) | (second << 2), (first >> 4) & 3u});
            root_dwords += 2;
        }
        if (root_dwords > max_root_dwords) {
            throw std::invalid_argument("Compact PRIV root parameter cost exceeds the D3D12 limit");
        }
    }

    const auto padding = payload.subspan(end);
    if (padding.size() > 3 || std::ranges::any_of(padding, [](std::byte value) { return value != std::byte{0}; })) {
        throw std::invalid_argument("Unsupported compact PRIV root signature padding");
    }
    return signature;
}

} // namespace project6::inspection

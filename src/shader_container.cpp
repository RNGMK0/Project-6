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
constexpr std::array dxbc{'D', 'X', 'B', 'C'};
constexpr std::array dxil{'D', 'X', 'I', 'L'};
constexpr std::array shdr{'S', 'H', 'D', 'R'};
constexpr std::array shex{'S', 'H', 'E', 'X'};

std::uint32_t read_word(std::span<const std::byte> bytes, std::size_t offset) {
    std::uint32_t result = 0;
    for (std::size_t i = 0; i < word_bytes; ++i) {
        result |= std::to_integer<std::uint32_t>(bytes[offset + i]) << (i * 8);
    }
    return result;
}

std::array<char, 4> read_fourcc(std::span<const std::byte> bytes, std::size_t offset) {
    return {
        std::to_integer<char>(bytes[offset]),
        std::to_integer<char>(bytes[offset + 1]),
        std::to_integer<char>(bytes[offset + 2]),
        std::to_integer<char>(bytes[offset + 3]),
    };
}

ShaderProgramMetadata program_version(std::uint32_t token, ShaderProgramEncoding encoding) {
    return {encoding, static_cast<std::uint16_t>(token >> 16),
            static_cast<std::uint8_t>((token >> 4) & 0xf),
            static_cast<std::uint8_t>(token & 0xf), std::nullopt};
}

ShaderProgramMetadata legacy_program(std::span<const std::byte> body) {
    constexpr std::size_t header = 2 * word_bytes;
    if (body.size() < header || body.size() % word_bytes != 0 ||
        read_word(body, word_bytes) != body.size() / word_bytes) {
        throw std::runtime_error("Invalid legacy shader program size");
    }
    return program_version(read_word(body, 0), ShaderProgramEncoding::LegacyTokens);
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
    return result;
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
        if (part.fourcc == dxil) {
            part.program = dxil_program(file.subspan(part.header_offset + part_header_bytes, part.size_bytes));
        } else if (part.fourcc == shdr || part.fourcc == shex) {
            part.program = legacy_program(file.subspan(part.header_offset + part_header_bytes, part.size_bytes));
        }
    }
    return result;
}

} // namespace project6::inspection

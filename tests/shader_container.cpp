#include "project6/shader_container.hpp"

#include <initializer_list>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {

using project6::inspection::inventory_shader_container;
using project6::inspection::ShaderProgramEncoding;
using Bytes = std::vector<std::byte>;
using Part = std::pair<std::string_view, Bytes>;

constexpr std::size_t header_bytes = 32;

void put_word(Bytes& bytes, std::size_t offset, std::uint32_t value) {
    for (std::size_t i = 0; i < 4; ++i) {
        bytes.at(offset + i) = static_cast<std::byte>((value >> (i * 8)) & 0xff);
    }
}

void put_fourcc(Bytes& bytes, std::size_t offset, std::string_view name) {
    for (const auto c : name) {
        bytes.at(offset++) = static_cast<std::byte>(c);
    }
}

Bytes make_container(std::initializer_list<Part> parts) {
    Bytes bytes(header_bytes + parts.size() * 4);
    put_fourcc(bytes, 0, "DXBC");
    put_word(bytes, 20, 1);
    put_word(bytes, 28, static_cast<std::uint32_t>(parts.size()));
    std::size_t index = 0;
    for (const auto& [name, payload] : parts) {
        const auto offset = bytes.size();
        put_word(bytes, header_bytes + index * 4, static_cast<std::uint32_t>(offset));
        bytes.resize(offset + 8);
        put_fourcc(bytes, offset, name);
        put_word(bytes, offset + 4, static_cast<std::uint32_t>(payload.size()));
        bytes.insert(bytes.end(), payload.begin(), payload.end());
        ++index;
    }
    put_word(bytes, 24, static_cast<std::uint32_t>(bytes.size()));
    return bytes;
}

Bytes make_legacy_program(std::uint32_t version) {
    Bytes body(12);
    put_word(body, 0, version);
    put_word(body, 4, 3);
    return body;
}

Bytes make_dxil_program() {
    Bytes body(32);
    put_word(body, 0, 0x00050068); // Compute, shader model 6.8.
    put_word(body, 4, 8); // Program size including header, in words.
    put_fourcc(body, 8, "DXIL");
    put_word(body, 12, 0x108); // DXIL version 1.8.
    put_word(body, 16, 20); // Offset relative to DXIL magic, with a four-byte gap.
    put_word(body, 20, 4);
    return body;
}

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void expect_error(const Bytes& bytes, std::string_view expected) {
    try {
        (void)inventory_shader_container(bytes);
    } catch (const std::runtime_error& error) {
        require(error.what() == expected, error.what());
        return;
    }
    throw std::runtime_error("Malformed DirectX container accepted");
}

void verify_inventory() {
    auto bytes = make_container({{"UNKN", {std::byte{0x80}}}, {"SHEX", make_legacy_program(0x00010051)}});
    const auto original = bytes;
    const auto legacy = inventory_shader_container(bytes);
    require(legacy.major_version == 1 && legacy.minor_version == 0 && legacy.size_bytes == bytes.size() &&
                legacy.parts.size() == 2,
            "Incorrect legacy container metadata");
    require(legacy.parts[0].fourcc == std::array{'U', 'N', 'K', 'N'} && !legacy.parts[0].program &&
                legacy.parts[0].header_offset == 40 && legacy.parts[0].size_bytes == 1,
            "Unknown part metadata was lost");
    const auto& part = legacy.parts[1];
    require(part.fourcc == std::array{'S', 'H', 'E', 'X'} && part.header_offset == 49 && part.size_bytes == 12,
            "Incorrect unaligned legacy part metadata");
    require(part.program && part.program->encoding == ShaderProgramEncoding::LegacyTokens &&
                part.program->shader_kind == 1 && part.program->shader_model_major == 5 &&
                part.program->shader_model_minor == 1 && !part.program->dxil,
            "Incorrect legacy shader program metadata");
    require(bytes == original, "Inventory modified the input");

    put_word(bytes, header_bytes, 49);
    put_word(bytes, header_bytes + 4, 40);
    const auto reordered = inventory_shader_container(bytes);
    require(reordered.parts[0].header_offset == 49 && reordered.parts[1].header_offset == 40,
            "Inventory lost the original part-table order");

    const auto shdr = inventory_shader_container(make_container({{"SHDR", make_legacy_program(0x40)}}));
    require(shdr.parts[0].program && shdr.parts[0].program->shader_kind == 0 &&
                shdr.parts[0].program->shader_model_major == 4,
            "SHDR program metadata was lost");

    const auto modern = inventory_shader_container(make_container({{"DXIL", make_dxil_program()}, {"RTS0", {}}}));
    const auto& program = modern.parts[0].program;
    require(program && program->encoding == ShaderProgramEncoding::Dxil && program->shader_kind == 5 &&
                program->shader_model_major == 6 && program->shader_model_minor == 8 &&
                program->dxil && program->dxil->major_version == 1 && program->dxil->minor_version == 8 &&
                program->dxil->size_bytes == 4 && !modern.parts[1].program,
            "Incorrect DXIL shader program metadata");
    require(inventory_shader_container(make_container({})).parts.empty(),
            "Empty container should report no parts");
}

void verify_malformed_containers() {
    Bytes bytes(31);
    expect_error(bytes, "Truncated DirectX container header");
    const auto original = make_container({{"UNKN", Bytes(16)}, {"TWO ", {}}});
    bytes = original;
    put_fourcc(bytes, 0, "DXIL");
    expect_error(bytes, "Expected DXBC container magic");
    bytes = original;
    put_word(bytes, 20, 0x10001);
    expect_error(bytes, "Unsupported DirectX container version");
    bytes = original;
    bytes.push_back(std::byte{0});
    expect_error(bytes, "Invalid DirectX container extent");
    bytes = original;
    put_word(bytes, 28, std::numeric_limits<std::uint32_t>::max());
    expect_error(bytes, "DirectX container part count exceeds its extent");
    bytes = original;
    put_word(bytes, header_bytes, 36);
    expect_error(bytes, "DirectX container part starts outside its payload");
    bytes = original;
    put_word(bytes, header_bytes, static_cast<std::uint32_t>(bytes.size() - 4));
    expect_error(bytes, "DirectX container part starts outside its payload");
    bytes = original;
    put_word(bytes, 44, std::numeric_limits<std::uint32_t>::max());
    expect_error(bytes, "DirectX container part exceeds its extent");
    bytes = original;
    put_word(bytes, header_bytes + 4, 40);
    expect_error(bytes, "Overlapping DirectX container parts");
    bytes = original;
    put_word(bytes, header_bytes + 4, 52); // A bogus header inside the unknown part's body.
    expect_error(bytes, "Overlapping DirectX container parts");

    constexpr std::uint32_t too_many_parts = 65537;
    bytes = make_container({});
    bytes.resize(header_bytes + 12 * too_many_parts);
    put_word(bytes, 24, static_cast<std::uint32_t>(bytes.size()));
    put_word(bytes, 28, too_many_parts);
    expect_error(bytes, "DirectX container part count exceeds the inventory limit");
}

void verify_malformed_programs() {
    expect_error(make_container({{"SHDR", Bytes(7)}}), "Invalid legacy shader program size");
    auto legacy = make_legacy_program(0x51);
    put_word(legacy, 4, 2);
    expect_error(make_container({{"SHDR", legacy}}), "Invalid legacy shader program size");
    expect_error(make_container({{"DXIL", Bytes(23)}}), "Truncated DXIL program header");

    auto modern = make_dxil_program();
    put_word(modern, 4, std::numeric_limits<std::uint32_t>::max());
    expect_error(make_container({{"DXIL", modern}}), "Invalid DXIL program size");
    modern = make_dxil_program();
    put_fourcc(modern, 8, "TEST");
    expect_error(make_container({{"DXIL", modern}}), "Invalid DXIL program magic");
    modern = make_dxil_program();
    put_word(modern, 16, 12);
    expect_error(make_container({{"DXIL", modern}}), "DXIL bitcode range lies outside the program");
    modern = make_dxil_program();
    put_word(modern, 16, std::numeric_limits<std::uint32_t>::max());
    expect_error(make_container({{"DXIL", modern}}), "DXIL bitcode range lies outside the program");
    modern = make_dxil_program();
    put_word(modern, 20, 5);
    expect_error(make_container({{"DXIL", modern}}), "DXIL bitcode range lies outside the program");
    modern = make_dxil_program();
    put_word(modern, 20, 0);
    expect_error(make_container({{"DXIL", modern}}), "DXIL bitcode range lies outside the program");
}

} // namespace

int main() {
    try {
        verify_inventory();
        verify_malformed_containers();
        verify_malformed_programs();
        std::cout << "Verified DirectX shader container metadata and malformed-input rejection\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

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

void verify_extended_parts_and_sgd5() {
    // 1. DXBC container with PSV0 (rt_size=52 matching dxc 10.0.26100), RTS0 v2, ISG1, OSG1.
    Bytes isg1_body(8 + 32, std::byte{0});
    put_word(isg1_body, 0, 1);
    put_word(isg1_body, 4, 8);

    Bytes psv0_body(4 + 52 + 8 + 24, std::byte{0});
    put_word(psv0_body, 0, 52);
    psv0_body[4 + 24] = std::byte{5}; // Compute
    put_word(psv0_body, 4 + 36, 8);
    put_word(psv0_body, 4 + 40, 8);
    put_word(psv0_body, 4 + 44, 1);
    put_word(psv0_body, 4 + 52, 1);       // res_count = 1
    put_word(psv0_body, 4 + 52 + 4, 24);  // stride = 24
    put_word(psv0_body, 4 + 52 + 8, 4);   // kind = 4 (raw SRV)
    put_word(psv0_body, 4 + 52 + 16, 2);  // t2
    put_word(psv0_body, 4 + 52 + 20, 2);

    // RTS0 v2: 1 CBV param (b0) + 1 descriptor table (SRV x2) + 1 static sampler.
    // Header(24) + 2 params(24) + cbv(12) + table_hdr(8) + range(24) + sampler(52) = 144.
    Bytes rts0_body(144, std::byte{0});
    put_word(rts0_body, 0, 2);     // version 1.1
    put_word(rts0_body, 4, 2);     // 2 params
    put_word(rts0_body, 8, 24);    // param array offset
    put_word(rts0_body, 12, 1);    // 1 static sampler
    put_word(rts0_body, 16, 92);   // sampler offset
    put_word(rts0_body, 20, 1);    // ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT
    put_word(rts0_body, 24, 2);    // param 0: CBV
    put_word(rts0_body, 28, 0);    // visibility ALL
    put_word(rts0_body, 32, 48);   // payload offset
    put_word(rts0_body, 36, 0);    // param 1: DescriptorTable
    put_word(rts0_body, 40, 0);    // visibility ALL
    put_word(rts0_body, 44, 60);   // payload offset
    put_word(rts0_body, 48, 3);    // register b3
    put_word(rts0_body, 52, 1);    // space 1
    put_word(rts0_body, 60, 1);    // 1 range
    put_word(rts0_body, 64, 68);   // ranges offset
    put_word(rts0_body, 68, 0);    // range_type = SRV
    put_word(rts0_body, 72, 2);    // num_descriptors = 2

    // Xbox DXIL part with XDAT table (0x0a xbop + 0x0d XBCH header) + trailer xbop.
    Bytes xbox_dxil(0x80, std::byte{0});
    put_word(xbox_dxil, 0, 0x00000066); // PS 6.6
    put_word(xbox_dxil, 4, static_cast<std::uint32_t>(xbox_dxil.size() / 4));
    put_fourcc(xbox_dxil, 8, "DXIL");
    put_word(xbox_dxil, 12, 0x106);
    put_word(xbox_dxil, 16, 0x58); // bitcode at 0x60 relative to part start (XDAT sits at 0x18)
    put_word(xbox_dxil, 20, 4);    // 4-byte bitcode at 0x60..0x64
    put_fourcc(xbox_dxil, 0x18, "XDAT");
    put_word(xbox_dxil, 0x1c, 2);  // 2 entries
    put_word(xbox_dxil, 0x20, 0x24);
    put_word(xbox_dxil, 0x24, 0x0a); // kind xbop
    put_word(xbox_dxil, 0x28, 0x3c); // off
    put_word(xbox_dxil, 0x2c, 4);    // size
    put_word(xbox_dxil, 0x30, 0x0d); // kind XBCH
    put_word(xbox_dxil, 0x34, 0x40); // off
    put_word(xbox_dxil, 0x38, 0x18); // size
    put_fourcc(xbox_dxil, 0x3c, "xbop");
    put_fourcc(xbox_dxil, 0x40, "XBCH");
    put_word(xbox_dxil, 0x44, 3);
    put_word(xbox_dxil, 0x50, 0x1234); // low32 of unpacked_size
    put_fourcc(xbox_dxil, 0x68, "xbop");

    const auto c = make_container({
        {"ISG1", isg1_body},
        {"PSV0", psv0_body},
        {"RTS0", rts0_body},
        {"DXIL", xbox_dxil},
    });
    const auto inv = inventory_shader_container(c);
    require(inv.parts.size() == 4, "Expected 4 parts");
    require(inv.parts[0].signature && inv.parts[0].signature->element_count == 1,
            "ISG1 element count mismatch");
    const auto& psv = inv.parts[1].psv;
    require(psv && psv->runtime_info_size == 52 && psv->shader_stage == 5 &&
                psv->compute_threads == std::array<std::uint32_t, 3>{8, 8, 1} &&
                psv->bindings.size() == 1 && psv->bindings[0].lower_bound == 2,
            "PSV0 metadata mismatch");
    const auto& rs = inv.parts[2].root_signature;
    require(rs && rs->version == 2 && rs->static_sampler_count == 1 && rs->flags == 1 &&
                rs->parameters.size() == 2 && rs->parameters[0].shader_register == 3 &&
                rs->parameters[0].register_space == 1 && rs->parameters[1].descriptor_count == 2 &&
                rs->parameters[1].range_types.size() == 1 && rs->parameters[1].range_types[0] == 0,
            "RTS0 metadata mismatch");
    const auto& xprog = inv.parts[3].program;
    require(xprog && xprog->xbox && xprog->xbox->has_xdat && xprog->xbox->has_xbop &&
                xprog->xbox->xdat_entry_kinds == std::vector<std::uint32_t>{0x0au, 0x0du} &&
                xprog->xbox->xbch_unpacked_bytes == 0x1234ULL,
            "Xbox XDAT/XBCH/xbop metadata mismatch");

    // 2. SGD5 0x000DDCE7 envelope scan (no proprietary payload needed).
    const std::string name = "VS_Synthetic_00112233_Wrapped";
    Bytes sgd5(32 + name.size() + 30, std::byte{0});
    std::size_t cur = 4;
    put_fourcc(sgd5, 0, "SGD5");
    sgd5[cur++] = static_cast<std::byte>(name.size() + 1);
    for (const char ch : name) {
        sgd5[cur++] = static_cast<std::byte>(ch);
    }
    sgd5[cur++] = std::byte{0};    // NUL
    sgd5[cur++] = std::byte{0x32}; // kind
    const std::uint32_t n = 12 + 8;
    put_word(sgd5, cur, n);
    put_word(sgd5, cur + 4, 0x000DDCE7u);
    put_word(sgd5, cur + 8, n);
    put_word(sgd5, cur + 12, 256);
    sgd5.resize(cur + 16 + 8);
    const auto recs = project6::inspection::scan_sgd5_envelopes(sgd5);
    require(recs.size() == 1 && recs[0].name == name && recs[0].kind == 0x32 &&
                recs[0].packed_payload_bytes == 8 && recs[0].unpacked_size_bytes == 256,
            "SGD5 envelope record scan mismatch");
}

} // namespace

int main() {
    try {
        verify_inventory();
        verify_malformed_containers();
        verify_malformed_programs();
        verify_extended_parts_and_sgd5();
        std::cout << "Verified DirectX shader container metadata, RTS0/PSV0/ISG1/XDAT/SGD5, and malformed-input rejection\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

#include "project6/shader_container.hpp"
#include "project6/priv_root_signature.hpp"
#if defined(_WIN32)
#include "project6/native_pixel_lowering.hpp"
#include "project6/native_vertex_lowering.hpp"
#endif

#include <charconv>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace {

std::vector<std::byte> read_container(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        throw std::runtime_error("Could not open shader container");
    }
    const auto end = static_cast<std::streamoff>(input.tellg());
    if (end < 0 || static_cast<std::uintmax_t>(end) > 0x80000000u ||
        static_cast<std::uintmax_t>(end) > std::numeric_limits<std::size_t>::max() ||
        end > std::numeric_limits<std::streamsize>::max()) {
        throw std::runtime_error("Shader container size is outside the supported range");
    }
    std::vector<std::byte> bytes(static_cast<std::size_t>(end));
    input.seekg(0);
    if (!bytes.empty() && !input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(end))) {
        throw std::runtime_error("Could not read shader container");
    }
    return bytes;
}

std::span<const std::byte> container_at(std::span<const std::byte> file, std::string_view text) {
    if (text.starts_with("0x")) text.remove_prefix(2);
    std::size_t offset = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), offset, 16);
    if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() ||
        offset > file.size() || file.size() - offset < 32) {
        throw std::runtime_error("Invalid hexadecimal DXBC file offset");
    }
    const auto remaining = file.subspan(offset);
    std::uint32_t size = 0;
    for (std::size_t i = 0; i < 4; ++i) size |= std::to_integer<std::uint32_t>(remaining[24 + i]) << (8 * i);
    if (size < 32 || size > remaining.size()) throw std::runtime_error("Embedded DXBC range exceeds the file");
    return remaining.first(size);
}

} // namespace

int main(int argc, char** argv) {
    using project6::inspection::ShaderProgramEncoding;
    const auto option = argc == 4 ? std::string_view(argv[3]) : std::string_view{};
    const bool lower_shader = option == "--lower-32-r" || option == "--lower-32-uint" ||
                              option == "--lower-32-abgr-a8" || option == "--lower-vertex";
    if (argc != 2 && argc != 3 && !lower_shader) {
        std::cerr << "Usage: p6_shader_inventory <shader.cso|image.exe>"
                     " [hex-container-offset [--lower-32-r|--lower-32-uint|--lower-32-abgr-a8|--lower-vertex]]\n";
        return 2;
    }
    try {
        const auto file = read_container(argv[1]);
        const auto bytes = argc >= 3 ? container_at(file, argv[2]) : std::span<const std::byte>(file);
        if (lower_shader) {
#if defined(_WIN32)
            using project6::inspection::NativePixelExport;
            if (option == "--lower-vertex") {
                std::cout << project6::inspection::lower_native_vertex_shader(bytes).hlsl;
            } else {
                auto export_variant = NativePixelExport::Float32R;
                if (option == "--lower-32-uint") export_variant = NativePixelExport::UInt32R;
                if (option == "--lower-32-abgr-a8") export_variant = NativePixelExport::Abgr32A8;
                std::cout << project6::inspection::lower_native_pixel_shader(bytes, export_variant).hlsl;
            }
            return std::cout ? 0 : 1;
#else
            throw std::runtime_error("Native shader lowering requires Windows SHA-256 support");
#endif
        }
        const auto inventory = project6::inspection::inventory_shader_container(bytes);
        std::cout << "DXBC " << inventory.major_version << '.' << inventory.minor_version
                  << " bytes=" << inventory.size_bytes << " parts=" << inventory.parts.size() << '\n';
        for (const auto& part : inventory.parts) {
            for (const auto character : part.fourcc) {
                std::cout << (character >= ' ' && character <= '~' ? character : '?');
            }
            std::cout << " offset=" << part.header_offset << " bytes=" << part.size_bytes;
            if (part.program) {
                const auto& program = *part.program;
                std::cout << (program.encoding == ShaderProgramEncoding::Dxil ? " dxil" : " legacy")
                          << " kind=" << program.shader_kind
                          << " sm=" << static_cast<unsigned>(program.shader_model_major)
                          << '.' << static_cast<unsigned>(program.shader_model_minor);
                if (program.dxil) {
                    std::cout << " bitcode_bytes=" << program.dxil->size_bytes
                              << " llvm_magic=" << program.dxil->has_llvm_bitcode_magic;
                }
                if (program.xbox) {
                    std::cout << " xdat=" << (program.xbox->has_xdat ? program.xbox->xdat_entry_kinds.size() : 0)
                              << " xbop=" << (program.xbox->has_xbop ? 1 : 0);
                    if (program.xbox->xbch_unpacked_bytes) {
                        std::cout << " xbch_unpacked=" << *program.xbox->xbch_unpacked_bytes;
                    }
                    if (program.xbox->xbch_range) {
                        const auto payload = bytes.subspan(static_cast<std::size_t>(part.header_offset) + 8,
                                                           part.size_bytes);
                        for (const auto& stage : project6::inspection::extract_xdat_fssm_stages(payload)) {
                            std::cout << " fssm_stage=" << static_cast<unsigned>(stage.metadata.stage)
                                      << "/wave" << (stage.metadata.wave64 ? 64 : 32)
                                      << "/" << stage.code.size() << "bytes";
                        }
                    }
                }
            }
            if (part.root_signature) {
                std::cout << " rts_v=" << part.root_signature->version
                          << " params=" << part.root_signature->parameters.size()
                          << " samplers=" << part.root_signature->static_sampler_count
                          << " flags=0x" << std::hex << part.root_signature->flags << std::dec;
            }
            if (part.priv_root_signature) {
                std::cout << " priv_params=" << static_cast<unsigned>(part.priv_root_signature->parameter_count)
                          << " priv_samplers=" << static_cast<unsigned>(part.priv_root_signature->static_sampler_count)
                          << " priv_flags=0x" << std::hex << part.priv_root_signature->flags
                          << " priv_hash=0x" << part.priv_root_signature->cache_hash_key << std::dec;
                const auto payload = std::span<const std::byte>(bytes).subspan(
                    static_cast<std::size_t>(part.header_offset) + 8, part.size_bytes);
                try {
                    const auto root = project6::inspection::decode_priv_direct_root_signature(payload);
                    using project6::inspection::PrivDirectParameterKind;
                    for (const auto& parameter : root.parameters) {
                        char prefix = 'b';
                        if (parameter.kind == PrivDirectParameterKind::ShaderResource) prefix = 't';
                        if (parameter.kind == PrivDirectParameterKind::UnorderedAccess) prefix = 'u';
                        std::cout << " priv_direct=" << prefix << parameter.shader_register
                                  << "/space" << parameter.register_space;
                        if (parameter.kind == PrivDirectParameterKind::Constants32) {
                            std::cout << "/" << parameter.constant_count << "dwords";
                        }
                    }
                } catch (const std::invalid_argument&) {
                    std::cout << " priv_direct=unsupported";
                }
            }
            if (part.signature) {
                std::cout << " elements=" << part.signature->element_count;
            }
            if (part.psv) {
                std::cout << " psv_stage=" << static_cast<unsigned>(part.psv->shader_stage)
                          << " rt=" << part.psv->runtime_info_size
                          << " bindings=" << part.psv->bindings.size();
            }
            if (part.fspx) {
                std::cout << " fspx_entries=" << part.fspx->entry_count
                          << " code_bytes=" << part.fspx->code_bytes;
            }
            std::cout << '\n';
        }
        const auto sgd5 = project6::inspection::scan_sgd5_envelopes(bytes);
        if (!sgd5.empty()) {
            std::cout << "SGD5 records=" << sgd5.size() << '\n';
        }
        return std::cout ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << "Shader inventory: " << error.what() << '\n';
        return 1;
    }
}

#include "project6/shader_container.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>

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

} // namespace

int main(int argc, char** argv) {
    using project6::inspection::ShaderProgramEncoding;
    if (argc != 2) {
        std::cerr << "Usage: p6_shader_inventory <shader.cso|shader.dxil>\n";
        return 2;
    }
    try {
        const auto inventory = project6::inspection::inventory_shader_container(read_container(argv[1]));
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
                    std::cout << " bitcode_bytes=" << program.dxil->size_bytes;
                }
            }
            std::cout << '\n';
        }
        return std::cout ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << "Shader inventory: " << error.what() << '\n';
        return 1;
    }
}

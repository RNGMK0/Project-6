#include "project6/pe_imports.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>

namespace {

using project6::inspection::PeImport;

std::vector<std::byte> read_image(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) {
        throw std::runtime_error("Could not open PE image for reading");
    }
    const auto end = static_cast<std::streamoff>(input.tellg());
    if (end < 0 || static_cast<std::uintmax_t>(end) > std::numeric_limits<std::size_t>::max() ||
        end > std::numeric_limits<std::streamsize>::max()) {
        throw std::runtime_error("Could not determine a readable PE image size");
    }
    std::vector<std::byte> bytes(static_cast<std::size_t>(end));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(end))) {
        throw std::runtime_error("Could not read PE image");
    }
    return bytes;
}

bool is_graphics_import(const PeImport& entry) {
    auto module = entry.module;
    std::ranges::transform(module, module.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return module.starts_with("d3d") || module.starts_with("dxgi") || module.starts_with("xg") ||
           module.starts_with("dstorage") || entry.name.starts_with("D3D12") ||
           entry.name.starts_with("XG") || entry.name == "SerializeVersionedRootSignature";
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2 || argc > 3 || (argc == 3 && std::string_view(argv[2]) != "--graphics")) {
        std::cerr << "Usage: p6_pe_import_inventory <image.exe> [--graphics]\n";
        return 2;
    }
    try {
        const auto inventory = project6::inspection::inventory_pe_imports(read_image(argv[1]));
        std::cout << std::hex << "machine=0x" << inventory.machine << "\ttimestamp=0x" << inventory.timestamp
                  << "\timage_size=0x" << inventory.image_size << '\t'
                  << (inventory.pe32_plus ? "PE32+" : "PE32") << '\n';
        std::cout << "module\tload\tsymbol\tlookup_slot_rva\taddress_slot_rva\n";
        for (const auto& entry : inventory.imports) {
            if (argc == 3 && !is_graphics_import(entry)) {
                continue;
            }
            std::cout << entry.module << '\t' << (entry.delay_loaded ? "delay" : "regular") << '\t';
            if (entry.ordinal) {
                std::cout << '#' << std::dec << *entry.ordinal << std::hex;
            } else {
                std::cout << entry.name;
            }
            std::cout << "\t0x" << entry.lookup_slot_rva << "\t0x" << entry.address_slot_rva << '\n';
        }
        return std::cout ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << "PE import inventory: " << error.what() << '\n';
        return 1;
    }
}

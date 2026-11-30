#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <vector>

inline std::vector<std::byte> read_image(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) throw std::runtime_error("Could not open PE image for reading");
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

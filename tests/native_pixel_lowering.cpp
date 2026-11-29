#include "project6/native_pixel_lowering.hpp"

#include <array>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

using project6::inspection::lower_native_pixel_shader;
using project6::inspection::NativePixelExport;
using project6::inspection::native_float32_pixel_container_bytes;
using project6::inspection::native_float32_pixel_file_offset;

template<typename Operation>
void rejects(Operation operation, const char* message) {
    try {
        operation();
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error(message);
}

void verify_guards() {
    rejects([] { (void)lower_native_pixel_shader({}, NativePixelExport::Float32R); },
            "Lowered an empty shader container");
    std::array<std::byte, native_float32_pixel_container_bytes> unrelated{};
    rejects([&] { (void)lower_native_pixel_shader(unrelated, NativePixelExport::Float32R); },
            "Lowered an unrelated same-size shader container");
    rejects([&] { (void)lower_native_pixel_shader(unrelated, static_cast<NativePixelExport>(1)); },
            "Lowered an unsupported native export variant");
}

void verify_local_shader(const char* path) {
    std::array<std::byte, native_float32_pixel_container_bytes> container{};
    std::ifstream image(path, std::ios::binary);
    image.seekg(static_cast<std::streamoff>(native_float32_pixel_file_offset));
    if (!image.read(reinterpret_cast<char*>(container.data()), static_cast<std::streamsize>(container.size()))) {
        throw std::runtime_error("Could not read the expected DXBC range from the local title image");
    }
    const auto shader = lower_native_pixel_shader(container, NativePixelExport::Float32R);
    if (shader.hlsl.empty() || shader.entry_point != "main" || shader.profile != "ps_6_0" ||
        shader.target_format != "R32_FLOAT") {
        throw std::runtime_error("Unexpected PC target for the verified Float32R shader");
    }
    rejects([&] { (void)lower_native_pixel_shader(container, static_cast<NativePixelExport>(1)); },
            "Lowered an unsupported export for the exact shader");
    container.back() ^= std::byte{1};
    rejects([&] { (void)lower_native_pixel_shader(container, NativePixelExport::Float32R); },
            "Lowered a mutated exact shader container");
    std::cout << "Verified exact local Float32R shader digest and emitted PC HLSL metadata\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 2) {
        std::cerr << "Usage: p6_native_pixel_lowering_test [local_title_image]\n";
        return 2;
    }
    try {
        verify_guards();
        if (argc == 2) {
            verify_local_shader(argv[1]);
        }
        std::cout << "Verified native pixel lowering rejects unsupported variants and inputs\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

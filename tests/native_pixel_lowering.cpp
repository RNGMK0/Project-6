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
using project6::inspection::native_uint32_pixel_container_bytes;
using project6::inspection::native_uint32_pixel_file_offset;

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
    const std::array<std::byte, native_float32_pixel_container_bytes> unrelated_float{};
    const std::array<std::byte, native_uint32_pixel_container_bytes> unrelated_uint{};
    rejects([&] { (void)lower_native_pixel_shader(unrelated_float, NativePixelExport::Float32R); },
            "Lowered an unrelated same-size Float32 shader container");
    rejects([&] { (void)lower_native_pixel_shader(unrelated_uint, NativePixelExport::UInt32R); },
            "Lowered an unrelated same-size UInt32 shader container");
    rejects([&] { (void)lower_native_pixel_shader(unrelated_float, static_cast<NativePixelExport>(255)); },
            "Lowered an unsupported native export variant");
}

template<std::size_t ContainerBytes>
void verify_local_shader(const char* path, std::size_t file_offset, NativePixelExport variant,
                         NativePixelExport other_variant, std::string_view target_format) {
    std::array<std::byte, ContainerBytes> container{};
    std::ifstream image(path, std::ios::binary);
    image.seekg(static_cast<std::streamoff>(file_offset));
    if (!image.read(reinterpret_cast<char*>(container.data()), static_cast<std::streamsize>(container.size()))) {
        throw std::runtime_error("Could not read the expected DXBC range from the local title image");
    }
    const auto shader = lower_native_pixel_shader(container, variant);
    if (shader.hlsl.empty() || shader.entry_point != "main" || shader.profile != "ps_6_0" ||
        shader.target_format != target_format) {
        throw std::runtime_error("Unexpected PC target for the verified shader");
    }
    rejects([&] { (void)lower_native_pixel_shader(container, other_variant); },
            "Lowered the exact shader with the other typed export");
    container.back() ^= std::byte{1};
    rejects([&] { (void)lower_native_pixel_shader(container, variant); },
            "Lowered a mutated exact shader container");
    std::cout << "Verified exact local " << target_format << " shader digest and emitted PC HLSL metadata\n";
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
            verify_local_shader<native_float32_pixel_container_bytes>(argv[1], native_float32_pixel_file_offset,
                NativePixelExport::Float32R, NativePixelExport::UInt32R, "R32_FLOAT");
            verify_local_shader<native_uint32_pixel_container_bytes>(argv[1], native_uint32_pixel_file_offset,
                NativePixelExport::UInt32R, NativePixelExport::Float32R, "R32_UINT");
        }
        std::cout << "Verified native pixel lowering rejects unsupported variants and inputs\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

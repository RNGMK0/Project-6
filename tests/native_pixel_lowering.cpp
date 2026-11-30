#include "project6/native_pixel_lowering.hpp"
#include "project6/native_vertex_lowering.hpp"

#include <array>
#include <cstring>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

using project6::inspection::lower_native_pixel_shader;
using project6::inspection::NativePixelExport;
using project6::inspection::native_alpha8_pixel_container_bytes;
using project6::inspection::native_alpha8_pixel_file_offset;
using project6::inspection::native_float32_pixel_container_bytes;
using project6::inspection::native_float32_pixel_file_offset;
using project6::inspection::native_uint32_pixel_container_bytes;
using project6::inspection::native_uint32_pixel_file_offset;
using project6::inspection::lower_native_vertex_shader;
using project6::inspection::native_uint32_vertex_container_bytes;
using project6::inspection::native_uint32_vertex_file_offset;
using project6::inspection::validate_native_vertex_shader_backing;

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
    const std::array<std::byte, native_alpha8_pixel_container_bytes> unrelated_alpha{};
    rejects([&] { (void)lower_native_pixel_shader(unrelated_float, NativePixelExport::Float32R); },
            "Lowered an unrelated same-size Float32 shader container");
    rejects([&] { (void)lower_native_pixel_shader(unrelated_uint, NativePixelExport::UInt32R); },
            "Lowered an unrelated same-size UInt32 shader container");
    rejects([&] { (void)lower_native_pixel_shader(unrelated_alpha, NativePixelExport::Abgr32A8); },
            "Lowered an unrelated same-size A8 shader container");
    rejects([&] { (void)lower_native_pixel_shader(unrelated_float, static_cast<NativePixelExport>(255)); },
            "Lowered an unsupported native export variant");
    const std::array<std::byte, native_uint32_vertex_container_bytes> unrelated_vertex{};
    rejects([] { (void)lower_native_vertex_shader({}); }, "Lowered an empty vertex shader container");
    rejects([&] { (void)lower_native_vertex_shader(unrelated_vertex); },
            "Lowered an unrelated same-size vertex shader container");
}

void verify_vertex_backing() {
    std::array<std::byte, 144> bytes{};
    const auto write_header = [&](std::size_t offset, std::uint32_t value) {
        std::memcpy(bytes.data() + offset, &value, sizeof(value));
    };
    write_header(0, (32u << 7) | (16u << 3) | 3);
    write_header(12, (80u << 7) | (24u << 3) | 4);
    if (!validate_native_vertex_shader_backing(bytes, 0, 3) ||
        !validate_native_vertex_shader_backing(bytes, 1, 2) ||
        validate_native_vertex_shader_backing(bytes, 0, 4) ||
        validate_native_vertex_shader_backing(bytes, 0, 0) ||
        validate_native_vertex_shader_backing(std::span(bytes).first(143), 0, 3) ||
        validate_native_vertex_shader_backing(std::span(bytes).first(15), 0, 3) ||
        validate_native_vertex_shader_backing(bytes, 0xffffffffu, 2) ||
        validate_native_vertex_shader_backing(bytes, 0x40000000u, 1)) {
        throw std::runtime_error("Vertex backing range validation disagrees with the original address calculation");
    }
    write_header(12, (80u << 7) | (24u << 3) | 5);
    if (!validate_native_vertex_shader_backing(std::span(bytes).first(76), 0, 3) ||
        validate_native_vertex_shader_backing(std::span(bytes).first(75), 0, 3)) {
        throw std::runtime_error("Vertex backing validation misclassified the varying-header fallback");
    }
}

void verify_local_vertex(const char* path) {
    std::array<std::byte, native_uint32_vertex_container_bytes> container{};
    std::ifstream image(path, std::ios::binary);
    image.seekg(native_uint32_vertex_file_offset);
    if (!image.read(reinterpret_cast<char*>(container.data()), static_cast<std::streamsize>(container.size()))) {
        throw std::runtime_error("Could not read the verified vertex DXBC range from the local title image");
    }
    const auto shader = lower_native_vertex_shader(container);
    if (shader.hlsl.empty() || shader.entry_point != "main" || shader.profile != "vs_6_0") {
        throw std::runtime_error("Unexpected PC target for the verified vertex shader");
    }
    container.back() ^= std::byte{1};
    rejects([&] { (void)lower_native_vertex_shader(container); }, "Lowered a mutated vertex container");
    std::cout << "Verified the exact local vertex shader digest and emitted PC HLSL metadata\n";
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
        verify_vertex_backing();
        if (argc == 2) {
            verify_local_shader<native_float32_pixel_container_bytes>(argv[1], native_float32_pixel_file_offset,
                NativePixelExport::Float32R, NativePixelExport::UInt32R, "R32_FLOAT");
            verify_local_shader<native_uint32_pixel_container_bytes>(argv[1], native_uint32_pixel_file_offset,
                NativePixelExport::UInt32R, NativePixelExport::Float32R, "R32_UINT");
            verify_local_shader<native_alpha8_pixel_container_bytes>(argv[1], native_alpha8_pixel_file_offset,
                NativePixelExport::Abgr32A8, NativePixelExport::UInt32R, "A8_UNORM");
            verify_local_vertex(argv[1]);
        }
        std::cout << "Verified native pixel lowering rejects unsupported variants and inputs\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

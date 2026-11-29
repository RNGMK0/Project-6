#include "project6/rhi.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {

template <typename Error, typename Operation>
void expect_error(Operation operation, const char* label) {
    try {
        operation();
    } catch (const Error&) {
        return;
    }
    throw std::runtime_error(label);
}

void verify_texture(const project6::rhi::Device& device, const project6::rhi::Device& other) {
    using project6::rhi::LinearRgba8View;
    constexpr std::uint32_t width = 65;
    constexpr std::uint32_t height = 7;
    auto texture = device.create_rgba8_texture(width, height);
    // Each tight row is 260 bytes, which exercises padding in the D3D12 footprint.
    std::vector<std::byte> pixels(width * height * 4);
    for (std::size_t i = 0; i < pixels.size(); ++i) {
        pixels[i] = static_cast<std::byte>((i + i / (width * 4u) * 17u) % 256);
    }
    device.upload(texture, pixels);
    if (device.readback(texture) != pixels) {
        throw std::runtime_error("Texture pixels differ after padded-row transfer");
    }

    expect_error<std::invalid_argument>([&] { (void)device.create_rgba8_texture(0, height); },
                                        "Accepted a zero-width texture");
    expect_error<std::invalid_argument>([&] { device.upload(texture, std::span(pixels).first(pixels.size() - 1)); },
                                        "Accepted a truncated texture upload");
    expect_error<std::invalid_argument>([&] { (void)other.readback(texture); },
                                        "Accepted a texture from another RHI device");
    if (device.readback(texture) != pixels) {
        throw std::runtime_error("An invalid upload changed the texture");
    }

    std::reverse(pixels.begin(), pixels.end());
    constexpr std::size_t source_offset = 19;
    constexpr std::size_t row_bytes = width * 4;
    constexpr std::size_t source_pitch = row_bytes + 13;
    std::vector<std::byte> padded(source_offset + source_pitch * (height - 1) + row_bytes, std::byte{0xed});
    for (std::size_t row = 0; row < height; ++row) {
        std::copy_n(pixels.data() + row * row_bytes, row_bytes, padded.data() + source_offset + row * source_pitch);
    }
    expect_error<std::invalid_argument>([&] {
        device.upload(texture, LinearRgba8View(padded, width - 1, height, source_offset, source_pitch));
    }, "Accepted a differently sized linear subresource");
    device.upload(texture, LinearRgba8View(padded, width, height, source_offset, source_pitch));
    if (device.readback(texture) != pixels) {
        throw std::runtime_error("Texture pixels differ after upload from a padded source subresource");
    }
}

void verify_trace_copy_shapes(const project6::rhi::Device& device) {
    using project6::rhi::LinearRgba8View;
    using project6::rhi::TextureFormat;
    using project6::rhi::TextureUsage;

    struct CopyShape {
        TextureFormat format;
        std::uint32_t width;
        std::uint32_t height;
        std::size_t row_bytes;
    };
    // Full-surface uploads and one-row readbacks from the reference trace.
    // Payloads are authored here. Uploads select subresource zero.
    constexpr std::array shapes{
        CopyShape{TextureFormat::Rgba8Unorm, 64, 128, 256},
        CopyShape{TextureFormat::Rgba8Srgb, 64, 150, 256},
        CopyShape{TextureFormat::R32Float, 64, 320, 256},
        CopyShape{TextureFormat::Rgba32Float, 5, 1, 80},
        CopyShape{TextureFormat::Rgba32Float, 1, 1, 16},
    };
    for (const auto& shape : shapes) {
        const auto texture = device.create_texture2d(shape.width, shape.height, shape.format);
        std::vector<std::byte> expected(shape.row_bytes * shape.height);
        for (std::size_t i = 0; i < expected.size(); ++i) {
            expected[i] = static_cast<std::byte>((i * 67 + shape.height + i / shape.row_bytes) % 256);
        }
        if (shape.format == TextureFormat::Rgba8Unorm || shape.format == TextureFormat::Rgba8Srgb) {
            device.enqueue_upload(texture, LinearRgba8View(expected, shape.width, shape.height, 0, shape.row_bytes));
        } else {
            device.upload(texture, expected);
        }
        if (device.readback(texture) != expected) {
            throw std::runtime_error("Trace-derived copy shape did not preserve all tightly packed row bytes");
        }
    }

    const auto unsupported = static_cast<TextureFormat>(0xff);
    expect_error<std::invalid_argument>([&] { (void)device.create_texture2d(1, 1, unsupported); },
                                        "Accepted an unknown texture format");
    const auto scalar = device.create_texture2d(1, 1, TextureFormat::R32Float);
    const std::array<std::byte, 4> row{};
    expect_error<std::invalid_argument>([&] { device.upload(scalar, LinearRgba8View(row, 1, 1, 0, 4)); },
                                        "Accepted an RGBA8 view for a scalar float texture");
    const auto rgba = device.create_rgba8_texture(1, 1, TextureUsage::RenderTarget);
    expect_error<std::invalid_argument>([&] { device.blit(scalar, rgba); },
                                        "Accepted a float texture in an RGBA8 blit");
}

constexpr std::size_t bc1_block_bytes = 8;

std::vector<std::byte> make_bc1_blocks(std::size_t count, std::uint16_t first_color) {
    std::vector<std::byte> bytes(count * bc1_block_bytes);
    for (std::size_t i = 0; i < count; ++i) {
        const auto color = static_cast<std::uint16_t>(first_color + i);
        bytes[i * bc1_block_bytes] = static_cast<std::byte>(color & 0xffu);
        bytes[i * bc1_block_bytes + 1] = static_cast<std::byte>(color >> 8);
    }
    return bytes;
}

void verify_bc1_atlas(const project6::rhi::Device& device, const project6::rhi::Device& other) {
    using project6::rhi::TextureFormat;
    using project6::rhi::TextureUsage;
    constexpr std::uint32_t source_columns = 4;
    constexpr std::uint32_t atlas_columns = 8;
    const auto source = device.create_texture2d(16, 12, TextureFormat::Bc1Unorm);
    const auto atlas = device.create_texture2d(32, 20, TextureFormat::Bc1Unorm);
    const auto tile = make_bc1_blocks(source_columns * 3, 0x7c00);
    auto expected = make_bc1_blocks(atlas_columns * 5, 0x03e0);
    device.upload(source, tile);
    device.upload(atlas, expected);
    const auto copy_expected_block = [&](std::uint32_t from_x, std::uint32_t from_y,
                                         std::uint32_t to_x, std::uint32_t to_y) {
        const auto input = (from_y * source_columns + from_x) * bc1_block_bytes;
        const auto output = (to_y * atlas_columns + to_x) * bc1_block_bytes;
        std::copy_n(tile.data() + input, bc1_block_bytes, expected.data() + output);
    };
    device.copy_texture_region(source, {4, 4, 8, 8}, atlas, 12, 4);
    for (std::uint32_t y = 0; y < 2; ++y) {
        for (std::uint32_t x = 0; x < 2; ++x) {
            copy_expected_block(1 + x, 1 + y, 3 + x, 1 + y);
        }
    }
    device.copy_texture_region(source, {12, 8, 4, 4}, atlas, 28, 16);
    copy_expected_block(3, 2, 7, 4);

    expect_error<std::invalid_argument>([&] { device.copy_texture_region(source, {1, 4, 4, 4}, atlas, 0, 0); },
                                        "Accepted a misaligned BC1 source origin");
    expect_error<std::invalid_argument>([&] { device.copy_texture_region(source, {0, 0, 6, 4}, atlas, 0, 0); },
                                        "Accepted a fractional BC1 block");
    expect_error<std::invalid_argument>([&] { device.copy_texture_region(source, {0, 0, 4, 4}, atlas, 2, 0); },
                                        "Accepted a misaligned BC1 destination");
    expect_error<std::out_of_range>([&] { device.copy_texture_region(source, {0, 8, 4, 8}, atlas, 0, 0); },
                                   "Accepted an out-of-bounds BC1 source box");
    expect_error<std::out_of_range>([&] { device.copy_texture_region(source, {0, 0, 8, 4}, atlas, 28, 0); },
                                   "Accepted an out-of-bounds BC1 destination box");
    expect_error<std::out_of_range>([&] {
        device.copy_texture_region(source, {std::numeric_limits<std::uint32_t>::max(), 0, 4, 4}, atlas, 0, 0);
    }, "Accepted a BC1 source origin that would overflow a box");
    expect_error<std::invalid_argument>([&] { device.copy_texture_region(atlas, {0, 0, 4, 4}, atlas, 4, 0); },
                                        "Accepted copies within one BC1 subresource");
    expect_error<std::invalid_argument>([&] { other.copy_texture_region(source, {0, 0, 4, 4}, atlas, 0, 0); },
                                        "Accepted a BC1 texture from another device");
    const auto rgba = device.create_rgba8_texture(16, 12);
    expect_error<std::invalid_argument>([&] { device.copy_texture_region(source, {0, 0, 4, 4}, rgba, 0, 0); },
                                        "Accepted a copy between incompatible texture formats");
    expect_error<std::invalid_argument>([&] { (void)device.create_texture2d(6, 4, TextureFormat::Bc1Unorm); },
                                        "Accepted a BC1 base extent with partial blocks");
    expect_error<std::invalid_argument>([&] {
        (void)device.create_texture2d(4, 4, TextureFormat::Bc1Unorm, TextureUsage::RenderTarget);
    }, "Accepted a BC1 render target");
    if (device.readback(atlas) != expected || device.readback(source) != tile) {
        throw std::runtime_error("BC1 atlas copy changed the source, region, or untouched atlas blocks");
    }
}

void verify_bc1_mips(const project6::rhi::Device& device) {
    using project6::rhi::TextureFormat;
    using project6::rhi::TextureUsage;
    constexpr std::uint32_t mip_count = 5;
    // The logical mip extents are 12x20, 6x10, 3x5, 1x2, and 1x1.
    constexpr std::array<std::size_t, mip_count> block_counts{15, 6, 2, 1, 1};
    const auto source = device.create_texture2d(12, 20, TextureFormat::Bc1Unorm, TextureUsage::Sampled, mip_count);
    const auto atlas = device.create_texture2d(12, 20, TextureFormat::Bc1Unorm, TextureUsage::Sampled, mip_count);
    std::array<std::vector<std::byte>, mip_count> source_data;
    std::array<std::vector<std::byte>, mip_count> expected;
    for (std::uint32_t mip = 0; mip < mip_count; ++mip) {
        source_data[mip] = make_bc1_blocks(block_counts[mip], static_cast<std::uint16_t>(0x1f00u + mip * 0x100u));
        expected[mip] = make_bc1_blocks(block_counts[mip], static_cast<std::uint16_t>(0x7c00u + mip * 0x100u));
        device.upload(source, source_data[mip], mip);
        device.upload(atlas, expected[mip], mip);
    }
    if (device.readback(atlas, 3) != expected[3] || device.readback(atlas, 4) != expected[4]) {
        throw std::runtime_error("BC1 tail upload did not preserve the packed 1x2 and 1x1 mip blocks");
    }

    // Mip 1 has an 8x12 physical extent. Copy the lower two blocks of its right column.
    device.copy_texture_region(source, {4, 4, 4, 8}, atlas, 4, 4, 1, 1);
    for (const std::size_t block : {3u, 5u}) {
        const auto offset = block * bc1_block_bytes;
        std::copy_n(source_data[1].data() + offset, bc1_block_bytes, expected[1].data() + offset);
    }

    // The same texture can be a copy source and destination on different subresources.
    device.copy_texture_region(atlas, {4, 8, 4, 4}, atlas, 0, 0, 1, 3);
    device.copy_texture_region(atlas, {0, 0, 4, 4}, atlas, 0, 0, 3, 4);
    std::copy_n(expected[1].data() + 5 * bc1_block_bytes, bc1_block_bytes, expected[3].data());
    expected[4] = expected[3];

    expect_error<std::out_of_range>([&] { device.upload(atlas, expected[4], mip_count); },
                                   "Accepted an invalid BC1 upload mip");
    expect_error<std::out_of_range>([&] { (void)device.readback(atlas, mip_count); },
                                   "Accepted an invalid BC1 readback mip");
    expect_error<std::out_of_range>([&] {
        device.copy_texture_region(source, {0, 0, 4, 4}, atlas, 0, 0, mip_count, 4);
    }, "Accepted an invalid BC1 source mip");
    expect_error<std::out_of_range>([&] {
        device.copy_texture_region(source, {0, 0, 4, 4}, atlas, 0, 0, 4, mip_count);
    }, "Accepted an invalid BC1 destination mip");
    expect_error<std::invalid_argument>([&] {
        device.upload(atlas, std::span(expected[4]).first(bc1_block_bytes - 1), 4);
    }, "Accepted a short packed BC1 tail block");
    expect_error<std::invalid_argument>([&] {
        device.copy_texture_region(source, {4, 4, 2, 4}, atlas, 4, 4, 1, 1);
    }, "Accepted a misaligned logical BC1 edge");
    expect_error<std::out_of_range>([&] {
        device.copy_texture_region(source, {4, 4, 8, 4}, atlas, 0, 4, 1, 1);
    }, "Accepted a source box outside the padded BC1 mip");
    expect_error<std::out_of_range>([&] {
        device.copy_texture_region(source, {0, 0, 8, 4}, atlas, 4, 4, 1, 1);
    }, "Accepted a destination box outside the padded BC1 mip");
    expect_error<std::invalid_argument>([&] {
        device.copy_texture_region(atlas, {0, 0, 4, 4}, atlas, 4, 0, 1, 1);
    }, "Accepted a copy within one BC1 subresource");

    for (std::uint32_t mip = 0; mip < mip_count; ++mip) {
        if (device.readback(atlas, mip) != expected[mip] || device.readback(source, mip) != source_data[mip]) {
            throw std::runtime_error("BC1 mip copy changed a selected block, sentinel block, or untouched mip");
        }
    }
}

void verify_blits(const project6::rhi::Device& device, const project6::rhi::Device& other) {
    using project6::rhi::BlitOptions;
    using project6::rhi::LinearRgba8View;
    using project6::rhi::TextureUsage;
    constexpr std::uint32_t width = 65;
    constexpr std::uint32_t height = 7;
    std::vector<std::byte> first(width * height * 4);
    std::vector<std::byte> second(first.size());
    for (std::size_t byte = 0; byte < first.size(); ++byte) {
        first[byte] = static_cast<std::byte>((byte * 7 + byte / (width * 4)) % 256);
        second[byte] = first[byte] ^ std::byte{0xff};
    }
    auto first_target = device.create_rgba8_texture(width, height, TextureUsage::RenderTarget);
    auto second_target = device.create_rgba8_texture(width, height, TextureUsage::RenderTarget);
    auto chained_target = device.create_rgba8_texture(width, height, TextureUsage::RenderTarget);
    auto default_target = device.create_rgba8_texture(width, height, TextureUsage::RenderTarget);
    const BlitOptions first_options{{1.0f, 0.0f, 2.0f, 1.0f}};
    const BlitOptions second_options{{0.0f, 1.0f, 1.0f, 2.0f}};
    const BlitOptions chain_options{{1.0f, 1.0f, 0.0f, 1.0f}};
    {
        auto first_source = device.create_rgba8_texture(width, height);
        auto second_source = device.create_rgba8_texture(width, height);
        expect_error<std::invalid_argument>([&] { device.blit(first_source, first_source); },
                                           "Accepted an aliased blit");
        expect_error<std::invalid_argument>([&] { device.blit(first_source, second_source); },
                                           "Accepted a sampled-only blit destination");
        expect_error<std::invalid_argument>([&] { other.blit(first_source, first_target); },
                                           "Accepted a blit from another device");
        expect_error<std::invalid_argument>([&] {
            device.blit(first_source, device.create_rgba8_texture(width - 1, height, TextureUsage::RenderTarget));
        }, "Accepted mismatched blit extents");

        auto cpu_upload = first;
        device.enqueue_upload(first_source, LinearRgba8View(cpu_upload, width, height, 0, width * 4));
        std::copy(second.begin(), second.end(), cpu_upload.begin());
        device.blit(first_source, first_target, first_options);

        device.enqueue_upload(second_source, LinearRgba8View(cpu_upload, width, height, 0, width * 4));
        std::ranges::fill(cpu_upload, std::byte{0});
        device.blit(second_source, second_target, second_options);
    }
    // Reuse both descriptor slots and sample two earlier outputs before reading any back.
    device.blit(first_target, chained_target, chain_options);
    device.blit(second_target, default_target);

    const auto apply_color = [](std::vector<std::byte> pixels, const BlitOptions& options) {
        for (std::size_t byte = 0; byte < pixels.size(); ++byte) {
            const auto value = std::to_integer<unsigned>(pixels[byte]) * options.color_multiplier[byte % 4];
            pixels[byte] = static_cast<std::byte>(static_cast<unsigned>(std::min(255.0f, value)));
        }
        return pixels;
    };
    const auto first_expected = apply_color(first, first_options);
    const auto second_expected = apply_color(second, second_options);
    if (device.readback(chained_target) != apply_color(first_expected, chain_options) ||
        device.readback(default_target) != second_expected || device.readback(first_target) != first_expected ||
        device.readback(second_target) != second_expected) {
        throw std::runtime_error("Queued blits did not preserve distinct texture and constant bindings");
    }
    device.wait_idle();
}

void verify(project6::rhi::Adapter adapter, bool validate) {
    using project6::rhi::Device;

    const Device device(adapter);
    auto original = device.create_buffer(8197);
    auto buffer = std::move(original);
    std::vector<std::byte> expected(buffer.size());
    for (std::size_t i = 0; i < expected.size(); ++i) {
        expected[i] = static_cast<std::byte>((i * 37 + i / 251) % 256);
    }

    device.upload(buffer, 0, expected);
    if (device.readback(buffer, 0, buffer.size()) != expected) {
        throw std::runtime_error("Initial upload differs from GPU readback");
    }

    const std::array patch{std::byte{0xcf}, std::byte{0x27}, std::byte{0x69}};
    const std::size_t first_patch = 4095;
    const std::size_t last_patch = buffer.size() - patch.size();
    for (const auto offset : {first_patch, last_patch}) {
        device.upload(buffer, offset, patch);
        std::copy(patch.begin(), patch.end(), expected.begin() + offset);
    }
    if (device.readback(buffer, first_patch, patch.size()) != std::vector(patch.begin(), patch.end())) {
        throw std::runtime_error("Partial readback differs across the page boundary");
    }

    expect_error<std::invalid_argument>([&] { (void)device.create_buffer(0); }, "Accepted a zero-sized buffer");
    expect_error<std::invalid_argument>([&] { device.upload(original, 0, patch); }, "Accepted a moved-from buffer");
    expect_error<std::out_of_range>([&] { device.upload(buffer, buffer.size() - 1, patch); },
                                   "Accepted an out-of-bounds upload");
    expect_error<std::out_of_range>([&] { (void)device.readback(buffer, 0, 0); }, "Accepted an empty readback");
    expect_error<std::out_of_range>([&] { (void)device.readback(buffer, 1, std::numeric_limits<std::size_t>::max()); },
                                   "Accepted an overflowing readback");

    const Device other(adapter);
    expect_error<std::invalid_argument>([&] { device.upload(other.create_buffer(3), 0, patch); },
                                        "Accepted a buffer from another RHI device");

    if (device.readback(buffer, 0, buffer.size()) != expected) {
        throw std::runtime_error("Partial uploads failed to preserve untouched GPU bytes");
    }
    verify_texture(device, other);
    verify_trace_copy_shapes(device);
    verify_bc1_atlas(device, other);
    verify_bc1_mips(device);
    verify_blits(device, other);
    if (validate) {
        device.check_gpu_validation();
        other.check_gpu_validation();
        std::cout << "D3D12 GPU-based validation reported no errors\n";
    }
    const auto& info = device.adapter_info();
    std::wcout << L"Verified queued uploads, five trace-derived copy shapes, BC1 atlas and mip copies, and four draws on "
               << info.name << L" (PCI " << std::hex << info.vendor_id << L':' << info.device_id
               << L", subsystem " << info.subsystem_id << L", LUID 0x" << info.luid << std::dec
               << L", dedicated VRAM " << info.dedicated_video_memory / (1024 * 1024) << L" MiB)\n";
}

} // namespace

int main(int argc, char** argv) {
    using project6::rhi::Adapter;
    using project6::rhi::Device;

    const auto option = argc >= 2 ? std::string_view(argv[1]) : std::string_view{};
    const bool validate = argc == 3 && std::string_view(argv[2]) == "--validate";
    if ((argc != 2 && !validate) || (option != "--hardware" && option != "--warp")) {
        std::cerr << "Usage: rhi_transfer_test (--hardware | --warp) [--validate]\n";
        return 2;
    }
    try {
        if (validate) {
            Device::enable_gpu_validation();
        }
        verify(option == "--warp" ? Adapter::Warp : Adapter::Hardware, validate);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

#include "project6/texture_replay.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {

using project6::rhi::Adapter;
using project6::rhi::BlitOptions;
using project6::rhi::Device;
using project6::rhi::LinearRgba8View;
using project6::rhi::ReplayBlitTexture;
using project6::rhi::ReplayCaptureTexture;
using project6::rhi::ReplayCopyTextureRegion;
using project6::rhi::ReplayCreateTexture;
using project6::rhi::ReplayReleaseTexture;
using project6::rhi::ReplayUploadPackedTexture;
using project6::rhi::ReplayUploadTexture;
using project6::rhi::TextureReplayCommand;
using project6::rhi::TextureFormat;
using project6::rhi::TextureUsage;
using project6::rhi::replay_texture_commands;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void verify_replay(const Device& device) {
    constexpr std::uint32_t width = 65;
    constexpr std::uint32_t height = 7;
    constexpr std::size_t row_bytes = width * 4;
    constexpr std::size_t pitch = row_bytes + 21;
    constexpr std::size_t source_offset = 7;
    std::vector<std::byte> pitched(source_offset + (height - 1) * pitch + row_bytes, std::byte{0xff});
    std::vector<std::byte> first_expected(row_bytes * height);
    std::vector<std::byte> final_expected(row_bytes * height);

    for (std::size_t row = 0; row < height; ++row) {
        for (std::size_t column = 0; column < width; ++column) {
            const auto x = (row * width + column) % 63;
            const auto red = (x + 1) * 4;
            const auto green = (x + 3) * 2;
            const auto blue = (x + 7) * 2;
            const auto alpha = (x + 1) * 4;
            const auto source = source_offset + row * pitch + column * 4;
            pitched[source] = static_cast<std::byte>(red);
            pitched[source + 1] = static_cast<std::byte>(green);
            pitched[source + 2] = static_cast<std::byte>(blue);
            pitched[source + 3] = static_cast<std::byte>(alpha);

            const auto output = row * row_bytes + column * 4;
            first_expected[output] = static_cast<std::byte>(red / 2);
            first_expected[output + 1] = static_cast<std::byte>(green);
            first_expected[output + 2] = static_cast<std::byte>(blue);
            first_expected[output + 3] = static_cast<std::byte>(alpha);
            final_expected[output] = static_cast<std::byte>(red / 4);
            final_expected[output + 1] = static_cast<std::byte>(green / 2);
            final_expected[output + 2] = static_cast<std::byte>(blue / 2);
            final_expected[output + 3] = static_cast<std::byte>(alpha / 2);
        }
    }

    const std::array<TextureReplayCommand, 14> commands{
        ReplayCreateTexture{1, width, height},
        ReplayCreateTexture{2, width, height, TextureUsage::RenderTarget},
        ReplayCreateTexture{3, width, height, TextureUsage::RenderTarget},
        ReplayCreateTexture{4, width, height, TextureUsage::RenderTarget},
        ReplayUploadTexture{1, LinearRgba8View(pitched, width, height, source_offset, pitch)},
        ReplayBlitTexture{1, 2, BlitOptions{{0.5f, 1.0f, 1.0f, 1.0f}}},
        ReplayReleaseTexture{1},
        ReplayBlitTexture{2, 3, BlitOptions{{1.0f, 0.5f, 0.5f, 1.0f}}},
        ReplayBlitTexture{3, 4, BlitOptions{{0.5f, 1.0f, 1.0f, 0.5f}}},
        ReplayReleaseTexture{3},
        ReplayCaptureTexture{4},
        ReplayReleaseTexture{4},
        ReplayCaptureTexture{2},
        ReplayReleaseTexture{2},
    };

    const auto captures = replay_texture_commands(device, commands);
    require(captures.size() == 2 && captures[0].id == 4 && captures[0].mip == 0 &&
            captures[1].id == 2 && captures[1].mip == 0,
            "Texture captures were lost or reordered");
    require(captures[0].pixels == final_expected, "Chained replay output differed from expected pixels");
    require(captures[1].pixels == first_expected, "First blit output differed after descriptor reuse");
}

constexpr std::array<std::byte, 8> bc1_block(std::uint16_t rgb565) {
    // One RGB565 endpoint and all zero selectors encode a uniform 4x4 block.
    return {static_cast<std::byte>(rgb565 & 0xffu), static_cast<std::byte>(rgb565 >> 8u)};
}

void verify_atlas_replay(const Device& device) {
    constexpr auto format = TextureFormat::Bc1Unorm;
    constexpr auto usage = TextureUsage::Sampled;
    constexpr std::array tile{
        bc1_block(0xf800), bc1_block(0x07e0), bc1_block(0x001f),
        bc1_block(0xffe0), bc1_block(0xf81f), bc1_block(0x07ff),
    };
    std::array<std::array<std::byte, 8>, 15> untouched;
    untouched.fill(bc1_block(0xffff));
    auto expected = untouched;
    expected[7] = tile[1];
    expected[8] = tile[2];
    expected[12] = tile[4];
    expected[13] = tile[5];

    const std::array<TextureReplayCommand, 16> commands{
        ReplayCreateTexture{1, 12, 8, usage, format},
        ReplayCreateTexture{2, 20, 12, usage, format},
        ReplayCreateTexture{3, 20, 12, usage, format},
        ReplayCreateTexture{4, 20, 12, TextureUsage::RenderTarget},
        ReplayUploadPackedTexture{1, std::as_bytes(std::span(tile))},
        ReplayUploadPackedTexture{2, std::as_bytes(std::span(untouched))},
        ReplayCopyTextureRegion{1, 2, {4, 0, 8, 8}, 8, 4},
        ReplayReleaseTexture{1},
        ReplayCaptureTexture{2},
        ReplayBlitTexture{2, 4},
        ReplayCopyTextureRegion{2, 3, {0, 0, 20, 12}, 0, 0},
        ReplayReleaseTexture{2},
        ReplayCaptureTexture{3},
        ReplayCaptureTexture{4},
        ReplayReleaseTexture{3},
        ReplayReleaseTexture{4},
    };
    const auto captures = replay_texture_commands(device, commands);
    require(captures.size() == 3 && captures[0].id == 2 && captures[1].id == 3 && captures[2].id == 4,
            "Atlas replay captures were lost or reordered");
    const auto expected_bytes = std::as_bytes(std::span(expected));
    require(std::ranges::equal(captures[0].pixels, expected_bytes) &&
            std::ranges::equal(captures[1].pixels, expected_bytes),
            "Atlas replay changed copied or sentinel BC1 blocks");

    using Pixel = std::array<std::uint8_t, 4>;
    std::array<Pixel, 15> colors{};
    colors.fill({255, 255, 255, 255});
    colors[7] = {0, 255, 0, 255};
    colors[8] = {0, 0, 255, 255};
    colors[12] = {255, 0, 255, 255};
    colors[13] = {0, 255, 255, 255};
    std::array<Pixel, 20 * 12> decoded{};
    for (std::size_t y = 0; y < 12; ++y) {
        for (std::size_t x = 0; x < 20; ++x) {
            decoded[y * 20 + x] = colors[y / 4 * 5 + x / 4];
        }
    }
    require(std::ranges::equal(captures[2].pixels, std::as_bytes(std::span(decoded))),
            "BC1 atlas shader output differs from the authored block colors");
}

void verify_mip_replay(const Device& device) {
    constexpr auto red = bc1_block(0xf800);
    constexpr auto green = bc1_block(0x07e0);
    constexpr auto blue = bc1_block(0x001f);
    constexpr auto yellow = bc1_block(0xffe0);
    constexpr std::array base{red, green, blue};
    constexpr std::array first_mip{blue, yellow};
    const auto base_bytes = std::as_bytes(std::span(base));
    const auto first_mip_bytes = std::as_bytes(std::span(first_mip));

    const std::array<TextureReplayCommand, 8> commands{
        ReplayCreateTexture{7, 12, 4, TextureUsage::Sampled, TextureFormat::Bc1Unorm, 3},
        ReplayUploadPackedTexture{7, base_bytes},
        ReplayUploadPackedTexture{7, first_mip_bytes, 1},
        ReplayCaptureTexture{7, 1},
        // The fresh 3x1 logical mip spans one complete physical block.
        ReplayCopyTextureRegion{7, 7, {4, 0, 4, 4}, 0, 0, 1, 2},
        ReplayCaptureTexture{7},
        ReplayCaptureTexture{7, 2},
        ReplayReleaseTexture{7},
    };
    const auto captures = replay_texture_commands(device, commands);
    require(captures.size() == 3 &&
            captures[0].id == 7 && captures[0].mip == 1 &&
            captures[1].id == 7 && captures[1].mip == 0 &&
            captures[2].id == 7 && captures[2].mip == 2,
            "Mip captures lost their texture ID, mip index, or ordering");
    require(std::ranges::equal(captures[0].pixels, first_mip_bytes) &&
            std::ranges::equal(captures[1].pixels, base_bytes) &&
            std::ranges::equal(captures[2].pixels, yellow),
            "Mip replay changed the unselected mip or copied the wrong block");
}

void rejects(const Device& device, std::span<const TextureReplayCommand> commands,
             std::string_view position, std::string_view diagnostic) {
    try {
        (void)replay_texture_commands(device, commands);
    } catch (const std::runtime_error& error) {
        const std::string_view what = error.what();
        require(what.starts_with(position) && what.find(diagnostic) != std::string_view::npos,
                error.what());
        return;
    }
    throw std::runtime_error("Invalid replay command was accepted");
}

void verify_rejections(const Device& device) {
    require(replay_texture_commands(device, {}).empty(), "Empty replay returned captures");

    const std::array<TextureReplayCommand, 1> zero_id{ReplayCreateTexture{0, 1, 1}};
    rejects(device, zero_id, "Texture replay command 1 (create)", "nonzero");

    const std::array<TextureReplayCommand, 2> duplicate{ReplayCreateTexture{1, 1, 1}, ReplayCreateTexture{1, 1, 1}};
    rejects(device, duplicate, "Texture replay command 2 (create)", "duplicate texture ID 1");

    const std::array<TextureReplayCommand, 3> recreated{
        ReplayCreateTexture{2, 1, 1}, ReplayReleaseTexture{2}, ReplayCreateTexture{2, 1, 1},
    };
    rejects(device, recreated, "Texture replay command 3 (create)", "cannot recreate released texture ID 2");

    const std::array<TextureReplayCommand, 2> unknown_destination{
        ReplayCreateTexture{3, 1, 1}, ReplayBlitTexture{3, 21},
    };
    rejects(device, unknown_destination, "Texture replay command 2 (blit)", "unknown texture ID 21");

    const std::array<TextureReplayCommand, 2> fresh_capture{
        ReplayCreateTexture{9, 1, 1}, ReplayCaptureTexture{9},
    };
    rejects(device, fresh_capture, "Texture replay command 2 (capture)", "uninitialized texture ID 9");

    const std::array<TextureReplayCommand, 3> fresh_source{
        ReplayCreateTexture{3, 1, 1}, ReplayCreateTexture{4, 1, 1, TextureUsage::RenderTarget}, ReplayBlitTexture{3, 4},
    };
    rejects(device, fresh_source, "Texture replay command 3 (blit)", "uninitialized texture ID 3");

    const std::array<std::byte, 4> row{std::byte{8}, std::byte{32}, std::byte{64}, std::byte{128}};
    const LinearRgba8View pixels(row, 1, 1, 0, 4);
    const std::array<TextureReplayCommand, 2> wrong_size{
        ReplayCreateTexture{3, 2, 1}, ReplayUploadTexture{3, pixels},
    };
    rejects(device, wrong_size, "Texture replay command 2 (upload)", "dimensions");

    const std::array<TextureReplayCommand, 6> released_after_submission{
        ReplayCreateTexture{1, 1, 1},
        ReplayCreateTexture{2, 1, 1, TextureUsage::RenderTarget},
        ReplayUploadTexture{1, pixels},
        ReplayBlitTexture{1, 2},
        ReplayReleaseTexture{1},
        ReplayCaptureTexture{1},
    };
    rejects(device, released_after_submission, "Texture replay command 6 (capture)", "released texture ID 1");
}

void verify_atlas_rejections(const Device& device) {
    constexpr auto format = TextureFormat::Bc1Unorm;
    constexpr auto usage = TextureUsage::Sampled;
    constexpr auto block = bc1_block(0xf800);
    constexpr std::array atlas{block, block};
    const std::array<TextureReplayCommand, 2> short_upload{
        ReplayCreateTexture{1, 4, 4, usage, format},
        ReplayUploadPackedTexture{1, std::span(block).first<7>()},
    };
    rejects(device, short_upload, "Texture replay command 2 (upload packed)", "size");

    const std::array<TextureReplayCommand, 4> fresh_atlas{
        ReplayCreateTexture{1, 4, 4, usage, format},
        ReplayCreateTexture{2, 8, 4, usage, format},
        ReplayUploadPackedTexture{1, block},
        ReplayCopyTextureRegion{1, 2, {0, 0, 4, 4}, 4, 0},
    };
    rejects(device, fresh_atlas, "Texture replay command 4 (copy region)", "uninitialized texture ID 2");

    const std::array<TextureReplayCommand, 5> misaligned{
        ReplayCreateTexture{1, 4, 4, usage, format},
        ReplayCreateTexture{2, 8, 4, usage, format},
        ReplayUploadPackedTexture{1, block},
        ReplayUploadPackedTexture{2, std::as_bytes(std::span(atlas))},
        ReplayCopyTextureRegion{1, 2, {0, 0, 4, 4}, 1, 0},
    };
    rejects(device, misaligned, "Texture replay command 5 (copy region)", "block aligned");

    const std::array<TextureReplayCommand, 4> wrong_format{
        ReplayCreateTexture{1, 4, 4, usage, format},
        ReplayCreateTexture{2, 4, 4},
        ReplayUploadPackedTexture{1, block},
        ReplayCopyTextureRegion{1, 2, {0, 0, 4, 4}, 0, 0},
    };
    rejects(device, wrong_format, "Texture replay command 4 (copy region)", "same format");

    const std::array<TextureReplayCommand, 4> released_source{
        ReplayCreateTexture{1, 4, 4, usage, format},
        ReplayCreateTexture{2, 4, 4, usage, format},
        ReplayReleaseTexture{1},
        ReplayCopyTextureRegion{1, 2, {0, 0, 4, 4}, 0, 0},
    };
    rejects(device, released_source, "Texture replay command 4 (copy region)", "released texture ID 1");
}

void verify_mip_rejections(const Device& device) {
    constexpr auto bc = TextureFormat::Bc1Unorm;
    constexpr auto usage = TextureUsage::Sampled;
    constexpr auto block = bc1_block(0xf800);
    constexpr std::array base{block, block};
    const auto base_bytes = std::as_bytes(std::span(base));

    const std::array<TextureReplayCommand, 3> fresh_source{
        ReplayCreateTexture{1, 8, 4, usage, bc, 3},
        ReplayUploadPackedTexture{1, base_bytes},
        ReplayCopyTextureRegion{1, 1, {0, 0, 4, 4}, 0, 0, 1, 2},
    };
    rejects(device, fresh_source, "Texture replay command 3 (copy region)", "uninitialized texture ID 1 mip 1");

    constexpr std::array atlas_base{block, block, block, block};
    const std::array<TextureReplayCommand, 5> fresh_destination{
        ReplayCreateTexture{1, 4, 4, usage, bc},
        ReplayCreateTexture{2, 16, 4, usage, bc, 3},
        ReplayUploadPackedTexture{1, block},
        ReplayUploadPackedTexture{2, std::as_bytes(std::span(atlas_base))},
        ReplayCopyTextureRegion{1, 2, {0, 0, 4, 4}, 4, 0, 0, 1},
    };
    rejects(device, fresh_destination, "Texture replay command 5 (copy region)", "uninitialized texture ID 2 mip 1");

    const std::array<TextureReplayCommand, 2> invalid_capture{
        ReplayCreateTexture{3, 8, 4, usage, bc, 2},
        ReplayCaptureTexture{3, 2},
    };
    rejects(device, invalid_capture, "Texture replay command 2 (capture)", "mip 2 out of range for texture ID 3");

    constexpr std::array<std::byte, 16> rgba{};
    const std::array<TextureReplayCommand, 5> pitched_and_blit{
        ReplayCreateTexture{1, 2, 2, usage, TextureFormat::Rgba8Unorm, 2},
        ReplayCreateTexture{2, 2, 2, TextureUsage::RenderTarget, TextureFormat::Rgba8Unorm, 2},
        ReplayUploadTexture{1, LinearRgba8View(rgba, 2, 2, 0, 8)},
        ReplayBlitTexture{1, 2},
        ReplayCaptureTexture{2, 1},
    };
    rejects(device, pitched_and_blit, "Texture replay command 5 (capture)", "uninitialized texture ID 2 mip 1");
}

} // namespace

int main(int argc, char** argv) {
    Adapter adapter = Adapter::Warp;
    bool validation = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view option(argv[i]);
        if (option == "--hardware") {
            adapter = Adapter::Hardware;
        } else if (option == "--warp") {
            adapter = Adapter::Warp;
        } else if (option == "--validate") {
            validation = true;
        } else {
            std::cerr << "Usage: rhi_texture_replay_test [--warp | --hardware] [--validate]\n";
            return 2;
        }
    }

    try {
        if (validation) {
            Device::enable_gpu_validation();
        }
        Device device(adapter);
        verify_rejections(device);
        verify_atlas_rejections(device);
        verify_mip_rejections(device);
        verify_replay(device);
        verify_atlas_replay(device);
        verify_mip_replay(device);
        if (validation) {
            device.check_gpu_validation();
        }
        const auto& info = device.adapter_info();
        std::wcout << L"Verified replay captures, BC1 atlas and mip copies, and recovery on " << info.name << L" (PCI "
                   << std::hex << info.vendor_id << L':' << info.device_id << L")\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

#include "project6/texture_replay.hpp"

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
using project6::rhi::ReplayCreateTexture;
using project6::rhi::ReplayReleaseTexture;
using project6::rhi::ReplayUploadTexture;
using project6::rhi::TextureReplayCommand;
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
    require(captures.size() == 2 && captures[0].id == 4 && captures[1].id == 2,
            "Texture captures were lost or reordered");
    require(captures[0].pixels == final_expected, "Chained replay output differed from expected pixels");
    require(captures[1].pixels == first_expected, "First blit output differed after descriptor reuse");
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
        verify_replay(device);
        if (validation) {
            device.check_gpu_validation();
        }
        const auto& info = device.adapter_info();
        std::wcout << L"Verified replay captures and recovery on " << info.name << L" (PCI "
                   << std::hex << info.vendor_id << L':' << info.device_id << L")\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

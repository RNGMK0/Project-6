#include "project6/texture_replay.hpp"

#include <algorithm>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>

namespace project6::rhi {
namespace {

template <typename... Operations>
struct ReplayVisitor : Operations... {
    using Operations::operator()...;
};

struct TextureState {
    std::optional<Device::Texture2D> handle;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    TextureFormat format = TextureFormat::Rgba8Unorm;
    std::vector<bool> initialized;
};

void check_id(TextureReplayId id) {
    if (id == 0) {
        throw std::invalid_argument("texture ID must be nonzero");
    }
}

void check_mip(TextureReplayId id, const TextureState& texture, std::uint32_t mip) {
    if (mip >= texture.initialized.size()) {
        throw std::out_of_range("mip " + std::to_string(mip) + " out of range for texture ID " +
                                std::to_string(id));
    }
}

void require_pixels(TextureReplayId id, const TextureState& texture, std::uint32_t mip) {
    check_mip(id, texture, mip);
    if (!texture.initialized[mip]) {
        throw std::invalid_argument("uninitialized texture ID " + std::to_string(id) +
                                    " mip " + std::to_string(mip));
    }
}

bool covers_destination_mip(const ReplayCopyTextureRegion& copy, const TextureState& destination) {
    const auto extent = [&](std::uint32_t base) {
        const auto texels = std::max(1u, base >> copy.destination_mip);
        return destination.format == TextureFormat::Bc1Unorm ? (texels + 3u) / 4u * 4u : texels;
    };
    return copy.destination_x == 0 && copy.destination_y == 0 &&
        copy.source_region.width == extent(destination.width) &&
        copy.source_region.height == extent(destination.height);
}

} // namespace

std::vector<TextureReplayCapture> replay_texture_commands(
    const Device& device, std::span<const TextureReplayCommand> commands) {
    std::unordered_map<TextureReplayId, TextureState> textures;
    std::vector<TextureReplayCapture> captures;
    std::string_view operation;

    const auto live_texture = [&](TextureReplayId id) -> TextureState& {
        check_id(id);
        const auto found = textures.find(id);
        if (found == textures.end()) {
            throw std::invalid_argument("unknown texture ID " + std::to_string(id));
        }
        if (!found->second.handle) {
            throw std::invalid_argument("released texture ID " + std::to_string(id));
        }
        return found->second;
    };

    const ReplayVisitor execute{
        [&](const ReplayCreateTexture& create) {
            operation = "create";
            check_id(create.id);
            auto [entry, inserted] = textures.try_emplace(create.id);
            if (!inserted) {
                const auto reason = entry->second.handle ? "duplicate texture ID "
                                                         : "cannot recreate released texture ID ";
                throw std::invalid_argument(reason + std::to_string(create.id));
            }
            entry->second.handle.emplace(device.create_texture2d(create.width, create.height, create.format,
                                                                 create.usage, create.mip_levels));
            entry->second.width = create.width;
            entry->second.height = create.height;
            entry->second.format = create.format;
            entry->second.initialized.resize(create.mip_levels);
        },
        [&](const ReplayUploadTexture& upload) {
            operation = "upload";
            auto& texture = live_texture(upload.id);
            device.enqueue_upload(*texture.handle, upload.pixels);
            texture.initialized[0] = true;
        },
        [&](const ReplayBlitTexture& blit) {
            operation = "blit";
            const auto& source = live_texture(blit.source);
            auto& destination = live_texture(blit.destination);
            require_pixels(blit.source, source, 0);
            device.blit(*source.handle, *destination.handle, blit.options);
            destination.initialized[0] = true;
        },
        [&](const ReplayCaptureTexture& capture) {
            operation = "capture";
            const auto& texture = live_texture(capture.id);
            require_pixels(capture.id, texture, capture.mip);
            captures.push_back({capture.id, device.readback(*texture.handle, capture.mip), capture.mip});
        },
        [&](const ReplayReleaseTexture& release) {
            operation = "release";
            live_texture(release.id).handle.reset();
        },
        [&](const ReplayUploadPackedTexture& upload) {
            operation = "upload packed";
            auto& texture = live_texture(upload.id);
            check_mip(upload.id, texture, upload.mip);
            device.upload(*texture.handle, upload.pixels, upload.mip);
            texture.initialized[upload.mip] = true;
        },
        [&](const ReplayCopyTextureRegion& copy) {
            operation = "copy region";
            const auto& source = live_texture(copy.source);
            auto& destination = live_texture(copy.destination);
            require_pixels(copy.source, source, copy.source_mip);
            check_mip(copy.destination, destination, copy.destination_mip);
            if (!covers_destination_mip(copy, destination)) {
                require_pixels(copy.destination, destination, copy.destination_mip);
            }
            device.copy_texture_region(*source.handle, copy.source_region, *destination.handle,
                                       copy.destination_x, copy.destination_y, copy.source_mip, copy.destination_mip);
            destination.initialized[copy.destination_mip] = true;
        },
    };

    for (std::size_t i = 0; i < commands.size(); ++i) {
        operation = "dispatch";
        try {
            std::visit(execute, commands[i]);
        } catch (const std::exception& error) {
            throw std::runtime_error("Texture replay command " + std::to_string(i + 1) +
                                     " (" + std::string(operation) + "): " + error.what());
        }
    }
    return captures;
}

} // namespace project6::rhi

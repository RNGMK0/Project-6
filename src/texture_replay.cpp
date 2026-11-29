#include "project6/texture_replay.hpp"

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
    bool initialized = false;
};

void check_id(TextureReplayId id) {
    if (id == 0) {
        throw std::invalid_argument("texture ID must be nonzero");
    }
}

void require_pixels(TextureReplayId id, const TextureState& texture) {
    if (!texture.initialized) {
        throw std::invalid_argument("uninitialized texture ID " + std::to_string(id));
    }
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
            entry->second.handle.emplace(device.create_rgba8_texture(create.width, create.height, create.usage));
        },
        [&](const ReplayUploadTexture& upload) {
            operation = "upload";
            auto& texture = live_texture(upload.id);
            device.enqueue_upload(*texture.handle, upload.pixels);
            texture.initialized = true;
        },
        [&](const ReplayBlitTexture& blit) {
            operation = "blit";
            const auto& source = live_texture(blit.source);
            auto& destination = live_texture(blit.destination);
            require_pixels(blit.source, source);
            device.blit(*source.handle, *destination.handle, blit.options);
            destination.initialized = true;
        },
        [&](const ReplayCaptureTexture& capture) {
            operation = "capture";
            const auto& texture = live_texture(capture.id);
            require_pixels(capture.id, texture);
            captures.push_back({capture.id, device.readback(*texture.handle)});
        },
        [&](const ReplayReleaseTexture& release) {
            operation = "release";
            live_texture(release.id).handle.reset();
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

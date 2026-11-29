#pragma once

#include "project6/rhi.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <variant>
#include <vector>

namespace project6::rhi {

using TextureReplayId = std::uint32_t;

struct ReplayCreateTexture {
    TextureReplayId id;
    std::uint32_t width;
    std::uint32_t height;
    TextureUsage usage = TextureUsage::Sampled;
    TextureFormat format = TextureFormat::Rgba8Unorm;
};

struct ReplayUploadTexture {
    TextureReplayId id;
    LinearRgba8View pixels;
};

struct ReplayBlitTexture {
    TextureReplayId source;
    TextureReplayId destination;
    BlitOptions options{};
};

struct ReplayCaptureTexture {
    TextureReplayId id;
};

struct ReplayReleaseTexture {
    TextureReplayId id;
};

struct ReplayUploadPackedTexture {
    TextureReplayId id;
    std::span<const std::byte> pixels;
};

struct ReplayCopyTextureRegion {
    TextureReplayId source;
    TextureReplayId destination;
    TextureRegion2D source_region;
    std::uint32_t destination_x;
    std::uint32_t destination_y;
};

using TextureReplayCommand = std::variant<ReplayCreateTexture, ReplayUploadTexture, ReplayBlitTexture,
                                          ReplayCaptureTexture, ReplayReleaseTexture, ReplayUploadPackedTexture,
                                          ReplayCopyTextureRegion>;

struct TextureReplayCapture {
    TextureReplayId id;
    std::vector<std::byte> pixels;
};

// Replays commands in order on one device. Each call begins with a fresh ID
// namespace, and an ID remains reserved after release. Uploads borrow CPU bytes
// until copied to staging. Blit and copy sources and captures require initialized
// textures. A copy into a fresh destination must cover the entire destination.
// Copy coordinates are in texels, with BC1 regions aligned to 4x4 blocks.
// Captures wait for preceding work and return packed texel or block rows in capture
// order. A failed command throws std::runtime_error with its one-based position.
// Previously submitted work can still complete afterward.
[[nodiscard]] std::vector<TextureReplayCapture> replay_texture_commands(
    const Device& device, std::span<const TextureReplayCommand> commands);

} // namespace project6::rhi

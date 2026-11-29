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
    std::uint32_t mip_levels = 1;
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
    std::uint32_t mip = 0;
};

struct ReplayReleaseTexture {
    TextureReplayId id;
};

struct ReplayUploadPackedTexture {
    TextureReplayId id;
    std::span<const std::byte> pixels;
    std::uint32_t mip = 0;
};

struct ReplayCopyTextureRegion {
    TextureReplayId source;
    TextureReplayId destination;
    TextureRegion2D source_region;
    std::uint32_t destination_x;
    std::uint32_t destination_y;
    std::uint32_t source_mip = 0;
    std::uint32_t destination_mip = 0;
};

using TextureReplayCommand = std::variant<ReplayCreateTexture, ReplayUploadTexture, ReplayBlitTexture,
                                          ReplayCaptureTexture, ReplayReleaseTexture, ReplayUploadPackedTexture,
                                          ReplayCopyTextureRegion>;

struct TextureReplayCapture {
    TextureReplayId id;
    std::vector<std::byte> pixels;
    std::uint32_t mip = 0;
};

// Replays commands in order on one device. Each call begins with a fresh ID
// namespace, and an ID remains reserved after release. Uploads borrow CPU bytes
// until copied to staging. Pitched uploads and blits operate on mip zero.
// Blit and copy sources and captures require initialized mips. A copy into
// a fresh destination mip must cover that whole mip. Copy coordinates are
// in texels, with BC1 regions aligned to 4x4 blocks and checked against the
// block-rounded mip extents.
// Captures wait for preceding work and return packed texel or block rows in capture
// order. A failed command throws std::runtime_error with its one-based position.
// Previously submitted work can still complete afterward.
[[nodiscard]] std::vector<TextureReplayCapture> replay_texture_commands(
    const Device& device, std::span<const TextureReplayCommand> commands);

} // namespace project6::rhi

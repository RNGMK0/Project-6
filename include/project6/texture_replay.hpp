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

using TextureReplayCommand = std::variant<ReplayCreateTexture, ReplayUploadTexture, ReplayBlitTexture,
                                          ReplayCaptureTexture, ReplayReleaseTexture>;

struct TextureReplayCapture {
    TextureReplayId id;
    std::vector<std::byte> pixels;
};

// Replays commands in order on one device. Each call begins with a fresh ID
// namespace, and an ID remains reserved after release. Uploads borrow CPU bytes
// until copied to staging. Blit sources and captures require initialized pixels.
// Captures wait for preceding work and return packed
// pixels in capture order. A failed command throws std::runtime_error with its
// one-based position. Previously submitted work can still complete afterward.
[[nodiscard]] std::vector<TextureReplayCapture> replay_texture_commands(
    const Device& device, std::span<const TextureReplayCommand> commands);

} // namespace project6::rhi

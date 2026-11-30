#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace project6::rhi {

// Bumped whenever the envelope layout or the meaning of the key changes. A stored blob with a
// different version is rejected before it can reach CreatePipelineLibrary.
inline constexpr std::uint32_t kPipelineCacheFormatVersion = 1U;
inline constexpr std::size_t kPipelineCacheHeaderBytes = 40U;

enum class PipelineCacheStatus {
    Disabled,         // caching turned off for this device
    Missing,          // no file at the configured path
    Empty,            // file exists but carries no envelope
    Loaded,           // envelope validated and handed to the pipeline library
    Corrupt,          // bad magic, checksum, length, or the library rejected the blob
    VersionMismatch,  // envelope written by a different cache format version
    KeyMismatch,      // envelope belongs to another root signature/shader/format/adapter key
};

[[nodiscard]] const char* pipeline_cache_status_name(PipelineCacheStatus status) noexcept;

/// A versioned identity for one pipeline's cached state. Everything that changes the compiled PSO
/// or its binding contract feeds the hash, so a blob produced for other inputs cannot be loaded.
struct PipelineCacheKey {
    std::uint64_t hash = 0;

    friend bool operator==(const PipelineCacheKey&, const PipelineCacheKey&) = default;
};

struct PipelineCacheParts {
    std::span<const std::byte> root_signature;
    std::span<const std::byte> vertex_shader;
    std::span<const std::byte> pixel_shader;
    std::uint32_t render_target_format = 0;
    std::uint32_t sample_count = 0;
    std::uint32_t adapter_vendor_id = 0;
    std::uint32_t adapter_device_id = 0;
    std::uint32_t adapter_subsystem_id = 0;
    std::string_view name;
};

[[nodiscard]] PipelineCacheKey compute_pipeline_cache_key(const PipelineCacheParts& parts) noexcept;

/// Wraps a serialized ID3D12PipelineLibrary in a self-describing envelope (magic, format version,
/// expected key, payload length and checksum) so a stale or damaged file is rejected, not used.
[[nodiscard]] std::vector<std::byte> encode_pipeline_cache(PipelineCacheKey key,
                                                          std::span<const std::byte> library_blob);

struct PipelineCacheDecodeResult {
    PipelineCacheStatus status = PipelineCacheStatus::Empty;
    PipelineCacheKey key{};
    std::vector<std::byte> blob;
};

[[nodiscard]] PipelineCacheDecodeResult decode_pipeline_cache(std::span<const std::byte> bytes,
                                                              PipelineCacheKey expected);

[[nodiscard]] PipelineCacheDecodeResult load_pipeline_cache_file(const std::filesystem::path& path,
                                                                 PipelineCacheKey expected);

/// Writes the envelope through a temporary file and only then replaces the destination, so a crash
/// cannot leave a half-written cache in place.
[[nodiscard]] bool store_pipeline_cache_file(const std::filesystem::path& path, PipelineCacheKey key,
                                             std::span<const std::byte> library_blob);

/// Deterministic per-user path: `%LOCALAPPDATA%\Project6\pipeline-cache\<name>.pso`, falling back to
/// the process temp directory when LOCALAPPDATA is unavailable.
[[nodiscard]] std::filesystem::path default_pipeline_cache_path(std::string_view name);

/// Cache accounting for one device. `hits` counts a pipeline restored through the library;
/// `misses` counts a fresh compile when no usable blob existed; `rebuilds` counts a fresh compile
/// after a stored blob was rejected (corrupt, version mismatch, key mismatch, or library refusal).
struct PipelineCacheStats {
    PipelineCacheStatus status = PipelineCacheStatus::Disabled;
    std::uint64_t key = 0;
    std::uint64_t hits = 0;
    std::uint64_t misses = 0;
    std::uint64_t rebuilds = 0;
    std::size_t blob_bytes = 0;
    bool stored = false;
    std::string path;
};

} // namespace project6::rhi

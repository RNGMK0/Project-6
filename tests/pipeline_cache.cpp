#include "project6/pipeline_cache.hpp"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string_view>
#include <vector>

using namespace project6::rhi;
namespace fs = std::filesystem;

namespace {

void require(bool cond, const char* msg) {
    if (!cond) {
        throw std::runtime_error(msg);
    }
}

std::vector<std::byte> text_bytes(std::string_view text) {
    std::vector<std::byte> out(text.size());
    if (!text.empty()) {
        std::memcpy(out.data(), text.data(), text.size());
    }
    return out;
}

std::span<const std::byte> span_of(const std::vector<std::byte>& bytes) {
    return {bytes.data(), bytes.size()};
}

void test_key_identity_and_sensitivity() {
    const auto root = text_bytes("root-signature-bytes");
    const auto vertex = text_bytes("vertex-shader-bytecode");
    const auto pixel = text_bytes("pixel-shader-bytecode");
    const PipelineCacheParts base{span_of(root), span_of(vertex), span_of(pixel), 28U, 1U,
                                  0x10DEU, 0x25A2U, 0x13B6U, "project6_blit_rgba8"};
    const auto key = compute_pipeline_cache_key(base);
    require(key == compute_pipeline_cache_key(base), "the cache key must be deterministic");
    require(key.hash != 0ULL, "the cache key must not be the empty hash");

    auto changed = base;
    changed.render_target_format = 87U;
    require(compute_pipeline_cache_key(changed) != key, "render-target format must feed the key");
    changed = base;
    changed.sample_count = 2U;
    require(compute_pipeline_cache_key(changed) != key, "sample count must feed the key");
    changed = base;
    changed.adapter_vendor_id = 0x1414U;
    require(compute_pipeline_cache_key(changed) != key, "adapter vendor must feed the key");
    changed = base;
    changed.adapter_device_id = 0x8C00U;
    require(compute_pipeline_cache_key(changed) != key, "adapter device must feed the key");
    changed = base;
    changed.adapter_subsystem_id = 0x0001U;
    require(compute_pipeline_cache_key(changed) != key, "adapter subsystem must feed the key");
    changed = base;
    changed.name = "project6_blit_other";
    require(compute_pipeline_cache_key(changed) != key, "the pipeline name must feed the key");

    const auto other_pixel = text_bytes("pixel-shader-bytecode-v2");
    PipelineCacheParts changed_shader = base;
    changed_shader.pixel_shader = span_of(other_pixel);
    require(compute_pipeline_cache_key(changed_shader) != key, "shader bytecode must feed the key");

    const auto other_root = text_bytes("root-signature-bytes-v2");
    PipelineCacheParts changed_root = base;
    changed_root.root_signature = span_of(other_root);
    require(compute_pipeline_cache_key(changed_root) != key, "root signature must feed the key");
}

void test_envelope_roundtrip_and_rejection() {
    const auto blob = text_bytes("serialized-id3d12-pipeline-library");
    const PipelineCacheKey key{0x0123456789ABCDEFULL};
    const auto encoded = encode_pipeline_cache(key, span_of(blob));

    const auto loaded = decode_pipeline_cache(span_of(encoded), key);
    require(loaded.status == PipelineCacheStatus::Loaded, "a valid envelope must load");
    require(loaded.key == key, "a valid envelope must report its key");
    require(loaded.blob == blob, "a valid envelope must round-trip the library bytes");

    require(decode_pipeline_cache({}, key).status == PipelineCacheStatus::Empty,
            "an empty file must be reported as empty");
    require(decode_pipeline_cache(span_of(encoded).first(3U), key).status ==
                PipelineCacheStatus::Corrupt,
            "a short header must be rejected as corrupt");

    auto wrong_magic = encoded;
    wrong_magic[0] = std::byte{0x00};
    require(decode_pipeline_cache(span_of(wrong_magic), key).status ==
                PipelineCacheStatus::Corrupt,
            "a wrong magic must be rejected as corrupt");

    auto newer_version = encoded;
    newer_version[8] = std::byte{static_cast<unsigned char>(kPipelineCacheFormatVersion + 1U)};
    require(decode_pipeline_cache(span_of(newer_version), key).status ==
                PipelineCacheStatus::VersionMismatch,
            "a different envelope version must be rejected as a version mismatch");

    auto truncated = encoded;
    truncated.pop_back();
    require(decode_pipeline_cache(span_of(truncated), key).status ==
                PipelineCacheStatus::Corrupt,
            "a truncated payload must be rejected as corrupt");

    auto flipped = encoded;
    flipped.back() ^= std::byte{0xFF};
    require(decode_pipeline_cache(span_of(flipped), key).status == PipelineCacheStatus::Corrupt,
            "a payload byte that breaks the checksum must be rejected as corrupt");

    require(decode_pipeline_cache(span_of(encoded), PipelineCacheKey{key.hash + 1ULL}).status ==
                PipelineCacheStatus::KeyMismatch,
            "an envelope for another key must be rejected as a key mismatch");

    require(std::string_view(pipeline_cache_status_name(PipelineCacheStatus::Loaded)) == "loaded",
            "status names must be stable for logging");
}

void test_file_store_load_and_fallback() {
    const auto directory = fs::temp_directory_path() / "project6_pipeline_cache_unit";
    std::error_code ec;
    fs::remove_all(directory, ec);

    const auto path = directory / "blit.pso";
    const PipelineCacheKey key{0xDEADBEEF12345678ULL};
    const auto blob = text_bytes("library-payload");

    require(load_pipeline_cache_file(path, key).status == PipelineCacheStatus::Missing,
            "a missing cache file must report Missing rather than failing");
    require(store_pipeline_cache_file(path, key, span_of(blob)), "storing a cache file must succeed");
    const auto loaded = load_pipeline_cache_file(path, key);
    require(loaded.status == PipelineCacheStatus::Loaded && loaded.blob == blob,
            "a stored cache file must load back byte-for-byte");

    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write("not-a-pipeline-cache", 20);
    }
    require(load_pipeline_cache_file(path, key).status == PipelineCacheStatus::Corrupt,
            "arbitrary bytes must be rejected as corrupt");
    require(store_pipeline_cache_file(path, key, span_of(blob)),
            "a corrupt cache file must be replaceable");
    require(load_pipeline_cache_file(path, key).status == PipelineCacheStatus::Loaded,
            "the replaced cache file must load");

    {
        std::ifstream in(path, std::ios::binary);
        const std::vector<char> all{std::istreambuf_iterator<char>(in),
                                    std::istreambuf_iterator<char>()};
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(all.data(), static_cast<std::streamsize>(all.size() / 2U));
    }
    require(load_pipeline_cache_file(path, key).status == PipelineCacheStatus::Corrupt,
            "a half-written cache file must be rejected as corrupt");
    require(store_pipeline_cache_file(path, key, span_of(blob)),
            "a truncated cache file must be replaceable");
    require(load_pipeline_cache_file(path, PipelineCacheKey{key.hash ^ 1ULL}).status ==
                PipelineCacheStatus::KeyMismatch,
            "a cache file for another key must be rejected");

    require(default_pipeline_cache_path("blit") == default_pipeline_cache_path("blit"),
            "the default cache path must be deterministic");
    require(default_pipeline_cache_path("blit").filename() == "blit.pso",
            "the default cache path must use the pipeline name");
    require(!default_pipeline_cache_path("blit").empty(), "the default cache path must not be empty");

    fs::remove_all(directory, ec);
}

} // namespace

int main() {
    try {
        test_key_identity_and_sensitivity();
        test_envelope_roundtrip_and_rejection();
        test_file_store_load_and_fallback();
    } catch (const std::exception& err) {
        std::cerr << "pipeline cache test failed: " << err.what() << '\n';
        return 1;
    }
    std::cout << "rhi_pipeline_cache_test passed (key identity, version rejection, corrupt "
                 "fallback, atomic store/reload)\n";
    return 0;
}

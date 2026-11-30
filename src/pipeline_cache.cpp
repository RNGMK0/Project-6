#include "project6/pipeline_cache.hpp"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <system_error>

namespace project6::rhi {

namespace {

constexpr std::uint64_t kFnvOffsetBasis = 1469598103934665603ULL;
constexpr std::uint64_t kFnvPrime = 1099511628211ULL;
constexpr std::array<unsigned char, 8> kMagic{'P', '6', 'P', 'S', 'O', 'C', 'H', 'E'};

void feed_bytes(std::uint64_t& hash, const void* data, std::size_t bytes) noexcept {
    const auto* bytes_ptr = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < bytes; ++i) {
        hash ^= bytes_ptr[i];
        hash *= kFnvPrime;
    }
}

void feed_u32(std::uint64_t& hash, std::uint32_t value) noexcept {
    const std::array<unsigned char, 4> bytes{
        static_cast<unsigned char>(value & 0xFFU),
        static_cast<unsigned char>((value >> 8U) & 0xFFU),
        static_cast<unsigned char>((value >> 16U) & 0xFFU),
        static_cast<unsigned char>((value >> 24U) & 0xFFU),
    };
    feed_bytes(hash, bytes.data(), bytes.size());
}

void feed_u64(std::uint64_t& hash, std::uint64_t value) noexcept {
    feed_u32(hash, static_cast<std::uint32_t>(value & 0xFFFFFFFFULL));
    feed_u32(hash, static_cast<std::uint32_t>((value >> 32U) & 0xFFFFFFFFULL));
}

void feed_span(std::uint64_t& hash, std::span<const std::byte> bytes) noexcept {
    feed_u64(hash, static_cast<std::uint64_t>(bytes.size()));
    if (!bytes.empty()) {
        feed_bytes(hash, bytes.data(), bytes.size());
    }
}

void put_u32(std::vector<std::byte>& out, std::size_t offset, std::uint32_t value) {
    for (std::size_t i = 0; i < 4; ++i) {
        out[offset + i] = static_cast<std::byte>((value >> (8U * i)) & 0xFFU);
    }
}

void put_u64(std::vector<std::byte>& out, std::size_t offset, std::uint64_t value) {
    for (std::size_t i = 0; i < 8; ++i) {
        out[offset + i] = static_cast<std::byte>((value >> (8U * i)) & 0xFFU);
    }
}

std::uint32_t get_u32(std::span<const std::byte> bytes, std::size_t offset) noexcept {
    std::uint32_t value = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        value |= static_cast<std::uint32_t>(std::to_integer<unsigned char>(bytes[offset + i]))
                 << (8U * i);
    }
    return value;
}

std::uint64_t get_u64(std::span<const std::byte> bytes, std::size_t offset) noexcept {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) {
        value |= static_cast<std::uint64_t>(std::to_integer<unsigned char>(bytes[offset + i]))
                 << (8U * i);
    }
    return value;
}

PipelineCacheDecodeResult rejected(PipelineCacheStatus status) {
    PipelineCacheDecodeResult result;
    result.status = status;
    return result;
}

} // namespace

const char* pipeline_cache_status_name(PipelineCacheStatus status) noexcept {
    switch (status) {
    case PipelineCacheStatus::Disabled:
        return "disabled";
    case PipelineCacheStatus::Missing:
        return "missing";
    case PipelineCacheStatus::Empty:
        return "empty";
    case PipelineCacheStatus::Loaded:
        return "loaded";
    case PipelineCacheStatus::Corrupt:
        return "corrupt";
    case PipelineCacheStatus::VersionMismatch:
        return "version-mismatch";
    case PipelineCacheStatus::KeyMismatch:
        return "key-mismatch";
    }
    return "unknown";
}

PipelineCacheKey compute_pipeline_cache_key(const PipelineCacheParts& parts) noexcept {
    std::uint64_t hash = kFnvOffsetBasis;
    feed_u32(hash, kPipelineCacheFormatVersion);
    feed_span(hash, std::span<const std::byte>(
                        reinterpret_cast<const std::byte*>(parts.name.data()), parts.name.size()));
    feed_u32(hash, parts.render_target_format);
    feed_u32(hash, parts.sample_count);
    feed_u32(hash, parts.adapter_vendor_id);
    feed_u32(hash, parts.adapter_device_id);
    feed_u32(hash, parts.adapter_subsystem_id);
    feed_span(hash, parts.root_signature);
    feed_span(hash, parts.vertex_shader);
    feed_span(hash, parts.pixel_shader);
    return PipelineCacheKey{hash};
}

std::vector<std::byte> encode_pipeline_cache(PipelineCacheKey key,
                                             std::span<const std::byte> library_blob) {
    std::vector<std::byte> out(kPipelineCacheHeaderBytes + library_blob.size());
    std::memcpy(out.data(), kMagic.data(), kMagic.size());
    put_u32(out, 8, kPipelineCacheFormatVersion);
    put_u32(out, 12, static_cast<std::uint32_t>(kPipelineCacheHeaderBytes));
    put_u64(out, 16, key.hash);
    put_u64(out, 24, static_cast<std::uint64_t>(library_blob.size()));
    std::uint64_t checksum = kFnvOffsetBasis;
    if (!library_blob.empty()) {
        feed_bytes(checksum, library_blob.data(), library_blob.size());
        std::memcpy(out.data() + kPipelineCacheHeaderBytes, library_blob.data(), library_blob.size());
    }
    put_u64(out, 32, checksum);
    return out;
}

PipelineCacheDecodeResult decode_pipeline_cache(std::span<const std::byte> bytes,
                                                PipelineCacheKey expected) {
    if (bytes.empty()) {
        return rejected(PipelineCacheStatus::Empty);
    }
    if (bytes.size() < kPipelineCacheHeaderBytes) {
        return rejected(PipelineCacheStatus::Corrupt);
    }
    if (std::memcmp(bytes.data(), kMagic.data(), kMagic.size()) != 0) {
        return rejected(PipelineCacheStatus::Corrupt);
    }
    if (get_u32(bytes, 8) != kPipelineCacheFormatVersion) {
        return rejected(PipelineCacheStatus::VersionMismatch);
    }
    if (get_u32(bytes, 12) != static_cast<std::uint32_t>(kPipelineCacheHeaderBytes)) {
        return rejected(PipelineCacheStatus::Corrupt);
    }
    const auto payload_bytes = get_u64(bytes, 24);
    if (payload_bytes != static_cast<std::uint64_t>(bytes.size() - kPipelineCacheHeaderBytes) ||
        payload_bytes == 0ULL) {
        return rejected(PipelineCacheStatus::Corrupt);
    }
    const auto payload = bytes.subspan(kPipelineCacheHeaderBytes);
    std::uint64_t checksum = kFnvOffsetBasis;
    feed_bytes(checksum, payload.data(), payload.size());
    if (get_u64(bytes, 32) != checksum) {
        return rejected(PipelineCacheStatus::Corrupt);
    }
    PipelineCacheDecodeResult result;
    result.key = PipelineCacheKey{get_u64(bytes, 16)};
    if (result.key != expected) {
        return rejected(PipelineCacheStatus::KeyMismatch);
    }
    result.status = PipelineCacheStatus::Loaded;
    result.blob.assign(payload.begin(), payload.end());
    return result;
}

PipelineCacheDecodeResult load_pipeline_cache_file(const std::filesystem::path& path,
                                                   PipelineCacheKey expected) {
    if (path.empty()) {
        return rejected(PipelineCacheStatus::Disabled);
    }
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec) {
        return rejected(PipelineCacheStatus::Missing);
    }
    if (size == 0ULL) {
        return rejected(PipelineCacheStatus::Empty);
    }
    if (size > 64ULL * 1024ULL * 1024ULL) {
        return rejected(PipelineCacheStatus::Corrupt);
    }
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        return rejected(PipelineCacheStatus::Corrupt);
    }
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!in) {
        return rejected(PipelineCacheStatus::Corrupt);
    }
    return decode_pipeline_cache(bytes, expected);
}

bool store_pipeline_cache_file(const std::filesystem::path& path, PipelineCacheKey key,
                               std::span<const std::byte> library_blob) {
    if (path.empty() || library_blob.empty()) {
        return false;
    }
    std::error_code ec;
    if (!path.parent_path().empty()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            return false;
        }
    }
    const auto bytes = encode_pipeline_cache(key, library_blob);
    auto temp = path;
    temp += ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        if (!out) {
            return false;
        }
        out.write(reinterpret_cast<const char*>(bytes.data()),
                  static_cast<std::streamsize>(bytes.size()));
        out.flush();
        if (!out) {
            std::filesystem::remove(temp, ec);
            return false;
        }
    }
    std::filesystem::rename(temp, path, ec);
    if (ec) {
        // Windows refuses to replace an existing file with rename; replace it explicitly and keep
        // the temporary file as the only partially-written artifact if the swap still fails.
        std::error_code ignored;
        std::filesystem::remove(path, ignored);
        std::filesystem::rename(temp, path, ec);
    }
    if (ec) {
        std::error_code ignored;
        std::filesystem::remove(temp, ignored);
        return false;
    }
    return true;
}

std::filesystem::path default_pipeline_cache_path(std::string_view name) {
    std::filesystem::path directory;
    std::string local_app_data;
#if defined(_MSC_VER)
    char* buffer = nullptr;
    std::size_t buffer_size = 0;
    if (_dupenv_s(&buffer, &buffer_size, "LOCALAPPDATA") == 0 && buffer != nullptr) {
        local_app_data.assign(buffer);
        std::free(buffer);
    }
#else
    if (const char* local = std::getenv("LOCALAPPDATA"); local != nullptr) {
        local_app_data.assign(local);
    }
#endif
    if (!local_app_data.empty()) {
        directory = std::filesystem::path(local_app_data) / "Project6" / "pipeline-cache";
    } else {
        std::error_code ec;
        directory = std::filesystem::temp_directory_path(ec);
        if (ec) {
            directory = ".";
        }
        directory /= "Project6";
        directory /= "pipeline-cache";
    }
    std::string leaf(name);
    for (auto& ch : leaf) {
        const bool safe = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                          (ch >= '0' && ch <= '9') || ch == '-' || ch == '_';
        if (!safe) {
            ch = '_';
        }
    }
    if (leaf.empty()) {
        leaf = "pipeline";
    }
    return directory / (leaf + ".pso");
}

} // namespace project6::rhi

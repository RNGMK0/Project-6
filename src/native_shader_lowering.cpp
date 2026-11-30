#include "project6/native_pixel_lowering.hpp"
#include "project6/native_vertex_lowering.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <stdexcept>

namespace project6::inspection {

namespace {

constexpr std::array<UCHAR, 32> float32_pixel_sha256{
    0x22, 0x61, 0xea, 0x02, 0xdc, 0xef, 0x7d, 0xe4,
    0x35, 0x16, 0x41, 0x72, 0x3d, 0x3e, 0x25, 0xec,
    0x8b, 0xc4, 0x77, 0xee, 0x24, 0x62, 0xd3, 0x75,
    0x1d, 0xa3, 0x72, 0x73, 0xa1, 0x33, 0x1f, 0xce,
};
constexpr std::array<UCHAR, 32> uint32_pixel_sha256{
    0x3d, 0xb1, 0x31, 0x9e, 0xe7, 0xdd, 0xea, 0x92,
    0xf6, 0xd8, 0x6b, 0x9f, 0xa3, 0xfa, 0x16, 0x17,
    0xf9, 0x69, 0xb8, 0x11, 0xcd, 0xf3, 0x92, 0x07,
    0x83, 0xa3, 0xfe, 0xb1, 0x6c, 0xf1, 0x83, 0x75,
};
constexpr std::array<UCHAR, 32> alpha8_pixel_sha256{
    0xc9, 0xf9, 0x9c, 0xce, 0x12, 0x96, 0x03, 0xaf,
    0xe7, 0x95, 0x04, 0x2c, 0xce, 0xd5, 0x90, 0xb5,
    0xf2, 0x5e, 0xb6, 0x64, 0x15, 0x0a, 0xbf, 0xf1,
    0x91, 0xf1, 0x49, 0x85, 0x39, 0xaa, 0xb8, 0x19,
};
constexpr std::array<UCHAR, 32> uint32_vertex_sha256{
    0x85, 0x74, 0xa8, 0x17, 0xbd, 0x27, 0x54, 0xb2,
    0x60, 0x39, 0x87, 0xe4, 0x5c, 0x84, 0x51, 0xdd,
    0xc2, 0xec, 0x15, 0x64, 0xa0, 0x4e, 0x7e, 0x54,
    0x7f, 0x68, 0xa5, 0xc6, 0x34, 0xa4, 0x6b, 0xd9,
};

// In the verified 32_R preset, the reachable PS instructions have one
// flat x-component read and one uncompressed, one-channel MRT0 export.
constexpr std::string_view float32_pixel_hlsl = R"hlsl(
float main(float4 position : SV_Position, nointerpolation float value : TEXCOORD0) : SV_Target0 {
    return value;
}
)hlsl";

// The corresponding patched UInt32 export consumes the same flat float
// component and presents its unchanged dword to an unsigned red target.
constexpr std::string_view uint32_pixel_hlsl = R"hlsl(
uint main(float4 position : SV_Position, nointerpolation float4 value : TEXCOORD0) : SV_Target0 {
    return asuint(value.x);
}
)hlsl";

// The reference translator uses the full 32_ABGR patch. Four flat inputs
// reach MRT0 unchanged before the A8_UNORM target stores the alpha component.
constexpr std::string_view alpha8_pixel_hlsl = R"hlsl(
float4 main(float4 position : SV_Position, nointerpolation float4 value : TEXCOORD0) : SV_Target0 {
    return value;
}
)hlsl";

constexpr std::string_view uint32_vertex_hlsl = R"hlsl(
ByteAddressBuffer vertexData : register(t0, space3);

struct VertexOutput {
    float4 position : SV_Position;
    float4 value : TEXCOORD0;
};

uint vertexByteOffset(uint header, uint vertexID) {
    uint strideBytes = (header >> 3) & 60u;
    uint baseBytes = (header >> 7) & 0x01fffffcu;
    return baseBytes + strideBytes * vertexID;
}

VertexOutput main(uint vertexID : SV_VertexID) {
    uint positionHeader = vertexData.Load(0);
    uint varyingHeader = vertexData.Load(12);
    uint3 position = 0;
    uint4 varying = 0;
    if ((positionHeader & 15u) == 3u) {
        position = vertexData.Load3(vertexByteOffset(positionHeader, vertexID));
    }
    if ((varyingHeader & 15u) == 4u) {
        varying = vertexData.Load4(vertexByteOffset(varyingHeader, vertexID));
    }
    VertexOutput result;
    result.position = float4(asfloat(position), 1.0f);
    result.value = asfloat(varying);
    return result;
}
)hlsl";

struct VerifiedPixel {
    std::size_t container_bytes;
    std::array<UCHAR, 32> sha256;
    NativePixelLowering output;
};

constexpr VerifiedPixel float32_pixel{
    native_float32_pixel_container_bytes, float32_pixel_sha256, {float32_pixel_hlsl, "main", "ps_6_0", "R32_FLOAT"},
};
constexpr VerifiedPixel uint32_pixel{
    native_uint32_pixel_container_bytes, uint32_pixel_sha256, {uint32_pixel_hlsl, "main", "ps_6_0", "R32_UINT"},
};
constexpr VerifiedPixel alpha8_pixel{
    native_alpha8_pixel_container_bytes, alpha8_pixel_sha256, {alpha8_pixel_hlsl, "main", "ps_6_0", "A8_UNORM"},
};

const VerifiedPixel& verified_pixel(NativePixelExport export_variant) {
    switch (export_variant) {
    case NativePixelExport::Float32R: return float32_pixel;
    case NativePixelExport::UInt32R: return uint32_pixel;
    case NativePixelExport::Abgr32A8: return alpha8_pixel;
    }
    throw std::invalid_argument("Unsupported native pixel export variant");
}

void verify_shader_digest(std::span<const std::byte> dxbc, std::size_t expected_bytes,
                          const std::array<UCHAR, 32>& expected_digest) {
    if (dxbc.size() != expected_bytes) {
        throw std::invalid_argument("Native shader lowering requires the verified complete DXBC container");
    }

    constexpr auto max_container_bytes = (std::max)({native_float32_pixel_container_bytes,
        native_uint32_pixel_container_bytes, native_alpha8_pixel_container_bytes, native_uint32_vertex_container_bytes});
    std::array<UCHAR, max_container_bytes> input{};
    std::ranges::transform(dxbc, input.begin(), [](std::byte value) { return std::to_integer<UCHAR>(value); });
    std::array<UCHAR, 32> digest{};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, input.data(), static_cast<ULONG>(dxbc.size()),
                   digest.data(), static_cast<ULONG>(digest.size())) < 0) {
        throw std::runtime_error("Could not hash the native shader container");
    }
    if (digest != expected_digest) {
        throw std::invalid_argument("DXBC digest has no verified native shader lowering");
    }
}

} // namespace

NativePixelLowering lower_native_pixel_shader(std::span<const std::byte> dxbc, NativePixelExport export_variant) {
    const auto& verified = verified_pixel(export_variant);
    verify_shader_digest(dxbc, verified.container_bytes, verified.sha256);
    return verified.output;
}

NativeVertexLowering lower_native_vertex_shader(std::span<const std::byte> dxbc) {
    verify_shader_digest(dxbc, native_uint32_vertex_container_bytes, uint32_vertex_sha256);
    return {uint32_vertex_hlsl, "main", "vs_6_0"};
}

bool validate_native_vertex_shader_backing(std::span<const std::byte> bytes,
    std::uint32_t first_vertex, std::uint32_t vertex_count) noexcept {
    constexpr std::size_t varying_header_offset = 12;
    constexpr std::uint64_t address_limit = std::uint64_t{std::numeric_limits<std::uint32_t>::max()} + 1;
    if (bytes.size() < varying_header_offset + sizeof(std::uint32_t) || vertex_count == 0) return false;

    const auto last_vertex = std::uint64_t{first_vertex} + vertex_count - 1;
    if (last_vertex >= address_limit) return false;

    const auto attribute_readable = [&](std::size_t header_offset, std::uint32_t components) {
        std::uint32_t header = 0;
        std::memcpy(&header, bytes.data() + header_offset, sizeof(header));
        if ((header & 15u) != components) return true;
        const auto base = (header >> 7) & 0x01fffffcu;
        const auto stride = (header >> 3) & 60u;
        const auto end = base + stride * last_vertex + components * sizeof(std::uint32_t);
        return end <= address_limit && end <= bytes.size();
    };
    return attribute_readable(0, 3) && attribute_readable(varying_header_offset, 4);
}

} // namespace project6::inspection

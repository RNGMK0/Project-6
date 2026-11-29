#include "project6/native_pixel_lowering.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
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

const VerifiedPixel& verified_pixel(NativePixelExport export_variant) {
    switch (export_variant) {
    case NativePixelExport::Float32R: return float32_pixel;
    case NativePixelExport::UInt32R: return uint32_pixel;
    }
    throw std::invalid_argument("Unsupported native pixel export variant");
}

} // namespace

NativePixelLowering lower_native_pixel_shader(std::span<const std::byte> dxbc, NativePixelExport export_variant) {
    const auto& verified = verified_pixel(export_variant);
    if (dxbc.size() != verified.container_bytes) {
        throw std::invalid_argument("Native pixel lowering requires the verified complete DXBC container");
    }

    constexpr auto max_container_bytes = (std::max)(native_float32_pixel_container_bytes, native_uint32_pixel_container_bytes);
    std::array<UCHAR, max_container_bytes> input{};
    std::ranges::transform(dxbc, input.begin(), [](std::byte value) { return std::to_integer<UCHAR>(value); });
    std::array<UCHAR, float32_pixel_sha256.size()> digest{};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, input.data(), static_cast<ULONG>(dxbc.size()),
                   digest.data(), static_cast<ULONG>(digest.size())) < 0) {
        throw std::runtime_error("Could not hash the native pixel shader container");
    }
    if (digest != verified.sha256) {
        throw std::invalid_argument("DXBC digest has no verified native pixel lowering");
    }

    return verified.output;
}

} // namespace project6::inspection

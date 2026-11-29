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

// In the verified 32_R preset, the reachable PS instructions have one
// flat x-component read and one uncompressed, one-channel MRT0 export.
constexpr std::string_view float32_pixel_hlsl = R"hlsl(
float main(float4 position : SV_Position, nointerpolation float value : TEXCOORD0) : SV_Target0 {
    return value;
}
)hlsl";

} // namespace

NativePixelLowering lower_native_pixel_shader(std::span<const std::byte> dxbc, NativePixelExport export_variant) {
    if (export_variant != NativePixelExport::Float32R) {
        throw std::invalid_argument("Unsupported native pixel export variant");
    }
    if (dxbc.size() != native_float32_pixel_container_bytes) {
        throw std::invalid_argument("Native pixel lowering requires the verified complete DXBC container");
    }

    std::array<UCHAR, native_float32_pixel_container_bytes> input{};
    std::ranges::transform(dxbc, input.begin(), [](std::byte value) { return std::to_integer<UCHAR>(value); });
    std::array<UCHAR, float32_pixel_sha256.size()> digest{};
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, input.data(), static_cast<ULONG>(input.size()),
                   digest.data(), static_cast<ULONG>(digest.size())) < 0) {
        throw std::runtime_error("Could not hash the native pixel shader container");
    }
    if (digest != float32_pixel_sha256) {
        throw std::invalid_argument("DXBC digest has no verified native pixel lowering");
    }

    return {float32_pixel_hlsl, "main", "ps_6_0", "R32_FLOAT"};
}

} // namespace project6::inspection

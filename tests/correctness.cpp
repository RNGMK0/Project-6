#include "project6/rhi.hpp"
#include "project6/xbox_texture_layout.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace {

using project6::rhi::Adapter;
using project6::rhi::BlitOptions;
using project6::rhi::Device;
using project6::rhi::TextureFormat;
using project6::rhi::TextureUsage;
using namespace project6::xbox;

void require(bool cond, const char* msg) {
    if (!cond) {
        throw std::runtime_error(msg);
    }
}

void test_format_support_and_channels(const Device& device) {
    for (const auto fmt : {TextureFormat::Rgba8Unorm, TextureFormat::Rgba8Srgb,
                           TextureFormat::Bgra8Unorm, TextureFormat::Bgra8Srgb,
                           TextureFormat::Rgba16Float, TextureFormat::Bc1Unorm,
                           TextureFormat::Bc3Unorm, TextureFormat::Bc5Unorm,
                           TextureFormat::Bc7Unorm}) {
        const auto support = device.format_support(fmt);
        require(support.sampled, "Expected sampled support for console-mapped host format");
        const bool is_bc = fmt == TextureFormat::Bc1Unorm || fmt == TextureFormat::Bc3Unorm ||
                           fmt == TextureFormat::Bc5Unorm || fmt == TextureFormat::Bc7Unorm;
        require(support.render_target == !is_bc, "Unexpected render-target support bit for host format");
    }

    // BGRA8 <-> RGBA8 channel swizzle correctness via D3D12 SRV sampling.
    const auto bgra = device.create_texture2d(4, 4, TextureFormat::Bgra8Unorm);
    const auto rgba_rt = device.create_texture2d(4, 4, TextureFormat::Rgba8Unorm, TextureUsage::RenderTarget);
    std::vector<std::byte> bgra_pixels(4 * 4 * 4);
    for (std::size_t i = 0; i < bgra_pixels.size(); i += 4) {
        bgra_pixels[i + 0] = std::byte{16};   // B
        bgra_pixels[i + 1] = std::byte{96};   // G
        bgra_pixels[i + 2] = std::byte{220};  // R
        bgra_pixels[i + 3] = std::byte{255};  // A
    }
    device.upload(bgra, bgra_pixels);
    require(device.readback(bgra) == bgra_pixels, "BGRA8 readback bytes altered");
    device.blit(bgra, rgba_rt);
    const auto swizzled = device.readback(rgba_rt);
    for (std::size_t i = 0; i < swizzled.size(); i += 4) {
        require(swizzled[i + 0] == std::byte{220} && swizzled[i + 1] == std::byte{96} &&
                    swizzled[i + 2] == std::byte{16} && swizzled[i + 3] == std::byte{255},
                "BGRA8 blit did not preserve R/G/B/A channel identity");
    }

    // RGBA16F HDR upload/readback and blit to RGBA8 RT.
    const auto hdr = device.create_texture2d(4, 4, TextureFormat::Rgba16Float);
    std::vector<std::byte> hdr_pixels(4 * 4 * 8);
    // Half floats: 0.5 (0x3800), 0.25 (0x3400), 1.0 (0x3C00), 1.0 (0x3C00)
    for (std::size_t i = 0; i < hdr_pixels.size(); i += 8) {
        hdr_pixels[i + 0] = std::byte{0x00}; hdr_pixels[i + 1] = std::byte{0x38};
        hdr_pixels[i + 2] = std::byte{0x00}; hdr_pixels[i + 3] = std::byte{0x34};
        hdr_pixels[i + 4] = std::byte{0x00}; hdr_pixels[i + 5] = std::byte{0x3C};
        hdr_pixels[i + 6] = std::byte{0x00}; hdr_pixels[i + 7] = std::byte{0x3C};
    }
    device.upload(hdr, hdr_pixels);
    require(device.readback(hdr) == hdr_pixels, "RGBA16F readback mismatch");
    device.blit(hdr, rgba_rt);
    const auto hdr_out = device.readback(rgba_rt);
    const auto near_byte = [](std::byte actual, int target) {
        return std::abs(std::to_integer<int>(actual) - target) <= 2;
    };
    require(near_byte(hdr_out[0], 128) && near_byte(hdr_out[1], 64) &&
                hdr_out[2] == std::byte{255} && hdr_out[3] == std::byte{255},
            "RGBA16F blit pixel values out of tolerance");

    // BC7 mode 6 solid white block (bytes 0=0xC0, 1..7=0xFF, 8=0x01, 9..15=0x00).
    const auto bc7 = device.create_texture2d(4, 4, TextureFormat::Bc7Unorm);
    std::array<std::byte, 16> bc7_white{};
    bc7_white[0] = std::byte{0xC0};
    for (std::size_t i = 1; i <= 7; ++i) {
        bc7_white[i] = std::byte{0xFF};
    }
    bc7_white[8] = std::byte{0x01};
    device.upload(bc7, bc7_white);
    device.blit(bc7, rgba_rt);
    const auto bc7_out = device.readback(rgba_rt);
    for (std::size_t i = 0; i < bc7_out.size(); i += 4) {
        require(bc7_out[i + 0] == std::byte{255} && bc7_out[i + 1] == std::byte{255} &&
                    bc7_out[i + 2] == std::byte{255} && bc7_out[i + 3] == std::byte{255},
                "BC7 solid white block did not decode to pure white");
    }

    // BC5 two-channel upload/readback roundtrip (16 bytes per 4x4 block).
    const auto bc5 = device.create_texture2d(8, 8, TextureFormat::Bc5Unorm);
    std::vector<std::byte> bc5_bytes(4 * 16, std::byte{0x5A});
    device.upload(bc5, bc5_bytes);
    require(device.readback(bc5) == bc5_bytes, "BC5 readback mismatch");
}

void test_streaming_xbox_tiled_mip_clamp(const Device& device) {
    // Reproduces streaming partial mip chain from Xbox Sw4KBS memory without black mip-0 sampling:
    // mip 0..1 stay uninitialized (zeros), only mip 2..6 exist in tiled console memory, and
    // host D3D12 SRV clamps MostDetailedMip=2 with a matching mip-2 subresource barrier.
    TextureDesc xbox_desc;
    xbox_desc.dimension = TextureDimension::Tex2D;
    xbox_desc.width = 64;
    xbox_desc.height = 64;
    xbox_desc.mip_levels = 7;
    xbox_desc.dxgi_format = 77;  // DXGI_FORMAT_BC3_UNORM (16B per 4x4 block)
    xbox_desc.swizzle = SwizzleMode::Sw4KBS;
    const auto layout = compute_texture_layout(xbox_desc);
    require(layout.error == LayoutError::None && layout.planes.size() == 1, "Failed Xbox BC3 layout");
    const auto& plane = layout.planes[0].layout;

    constexpr std::uint32_t resident_mip = 2;  // 16x16 texels -> 4x4 BC3 blocks
    const std::size_t resident_bytes = static_cast<std::size_t>(plane.bytes_from_mip(resident_mip));
    require(resident_bytes < plane.size_bytes, "Expected streaming byte span smaller than full chain");

    const auto& m2 = plane.mips[resident_mip];
    const std::size_t linear_row_pitch = static_cast<std::size_t>(m2.width_elements) * plane.element_bytes;
    std::vector<std::byte> bc3_green(linear_row_pitch * m2.height_elements, std::byte{0});
    for (std::size_t off = 0; off < bc3_green.size(); off += 16) {
        // Alpha endpoints = 255 -> A=255; RGB565 endpoints = 0x07E0 -> R=0, G=255, B=0.
        bc3_green[off + 0] = std::byte{0xFF};
        bc3_green[off + 1] = std::byte{0xFF};
        bc3_green[off + 8] = std::byte{0xE0};
        bc3_green[off + 9] = std::byte{0x07};
        bc3_green[off + 10] = std::byte{0xE0};
        bc3_green[off + 11] = std::byte{0x07};
    }

    // Tile into a full-size scratch buffer first, slice to resident [bytes_from_mip(2)),
    // then detile purely from the truncated streaming view before uploading to host RHI.
    std::vector<std::byte> console_vram(static_cast<std::size_t>(plane.size_bytes), std::byte{0});
    require(plane.tile(console_vram, resident_mip, 0, bc3_green, linear_row_pitch, bc3_green.size()) ==
                LayoutError::None,
            "Failed tiling BC3 mip 2");
    std::vector<std::byte> streaming_slice(console_vram.begin(), console_vram.begin() + resident_bytes);
    std::vector<std::byte> host_linear(bc3_green.size(), std::byte{0});
    require(plane.detile(streaming_slice, resident_mip, 0, host_linear, linear_row_pitch, host_linear.size()) ==
                LayoutError::None,
            "Failed detiling BC3 mip 2 from streaming suffix");
    require(host_linear == bc3_green, "Detiled BC3 mip 2 bytes differed from source");

    const auto bc3_tex = device.create_texture2d(64, 64, TextureFormat::Bc3Unorm, TextureUsage::Sampled, 7);
    // Explicitly zero mip 0 on GPU so any unclamped sampler read shows black instead of green.
    const std::vector<std::byte> zero_mip0(16 * 16 * 16, std::byte{0});
    device.upload(bc3_tex, zero_mip0, 0);
    device.upload(bc3_tex, host_linear, resident_mip);

    const auto rt_16 = device.create_texture2d(16, 16, TextureFormat::Rgba8Unorm, TextureUsage::RenderTarget);
    device.blit(bc3_tex, rt_16, BlitOptions{{1.0f, 1.0f, 1.0f, 1.0f}, resident_mip});
    const auto rendered = device.readback(rt_16);
    for (std::size_t i = 0; i < rendered.size(); i += 4) {
        require(rendered[i + 0] == std::byte{0} && rendered[i + 1] == std::byte{255} &&
                    rendered[i + 2] == std::byte{0} && rendered[i + 3] == std::byte{255},
                "Resident-mip clamped blit sampled wrong/black texel");
    }
}

}  // namespace

int main(int argc, char** argv) {
    Adapter adapter = Adapter::Warp;
    bool validate = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--hardware") {
            adapter = Adapter::Hardware;
        } else if (arg == "--warp") {
            adapter = Adapter::Warp;
        } else if (arg == "--validate") {
            validate = true;
        } else {
            std::cerr << "Unknown option: " << arg << '\n';
            return 2;
        }
    }
    try {
        if (validate) {
            Device::enable_gpu_validation();
        }
        Device device(adapter);
        test_format_support_and_channels(device);
        test_streaming_xbox_tiled_mip_clamp(device);
        if (validate) {
            device.check_gpu_validation();
        }
        std::wcout << L"rhi_correctness_test passed on " << device.adapter_name() << L'\n';
        return 0;
    } catch (const std::exception& err) {
        std::cerr << "rhi_correctness_test failed: " << err.what() << '\n';
        return 1;
    }
}

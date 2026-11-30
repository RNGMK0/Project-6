#include "project6/rhi.hpp"
#include "project6/xbox_texture_layout.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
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

void test_depth_twin_reinterpret_and_pso_cache(const Device& device, Adapter adapter, bool validate) {
    // 1. Format support contract check for depth, UAV twin, and non-RT sharedexp format.
    const auto d32_sup = device.format_support(TextureFormat::D32Float);
    require(d32_sup.sampled && !d32_sup.render_target && d32_sup.depth_stencil,
            "Unexpected D32Float FormatSupport flags");
    const auto r32u_sup = device.format_support(TextureFormat::R32Uint);
    require(r32u_sup.typed_uav && r32u_sup.render_target,
            "Unexpected R32Uint FormatSupport flags");
    const auto exp_sup = device.format_support(TextureFormat::R9G9B9E5SharedExp);
    require(exp_sup.sampled, "Expected sampled support for R9G9B9E5SharedExp");
    if (adapter == Adapter::Hardware) {
        // Real PC GPUs require the RGBA16F fallback when a title uses R9G9B9E5 as RT/UAV.
        require(!exp_sup.render_target, "Unexpected hardware RT support on R9G9B9E5SharedExp");
    }

    // 2. Depth clear -> GPU reinterpret copy into R32Uint twin + R32_FLOAT SRV blit.
    const auto depth = device.create_texture2d(4, 4, TextureFormat::D32Float, TextureUsage::DepthStencil);
    const auto uav_twin = device.create_texture2d(4, 4, TextureFormat::R32Uint, TextureUsage::RenderTarget);
    device.clear_depth(depth, 0.5f);
    device.copy_reinterpret(depth, uav_twin);
    const auto raw_u32 = device.readback(uav_twin);
    require(raw_u32.size() == 4 * 4 * 4, "Depth twin readback size mismatch");
    for (std::size_t i = 0; i < raw_u32.size(); i += 4) {
        // IEEE-754 float 0.5f == 0x3F000000 LE -> [00, 00, 00, 3F]
        require(raw_u32[i + 0] == std::byte{0x00} && raw_u32[i + 1] == std::byte{0x00} &&
                    raw_u32[i + 2] == std::byte{0x00} && raw_u32[i + 3] == std::byte{0x3F},
                "Depth->R32Uint reinterpret copy bits do not equal 0.5f");
    }

    const auto rt_4 = device.create_texture2d(4, 4, TextureFormat::Rgba8Unorm, TextureUsage::RenderTarget);
    device.blit(depth, rt_4);
    const auto depth_rgb = device.readback(rt_4);
    const auto near_byte = [](std::byte actual, int target) {
        return std::abs(std::to_integer<int>(actual) - target) <= 2;
    };
    require(near_byte(depth_rgb[0], 128) && depth_rgb[1] == std::byte{0} && depth_rgb[2] == std::byte{0},
            "D32Float SRV blit value mismatch");

    // 3. Cross-format GPU alias reinterpretation: written as R32Uint -> read as R9G9B9E5SharedExp (`42 -> 67` fix).
    // exp = 16 (scale 2^-8), R = 256 (1.0), G = 128 (0.5), B = 64 (0.25)
    const std::uint32_t packed_e5 = (16U << 27U) | (64U << 18U) | (128U << 9U) | 256U;
    std::vector<std::byte> raw_words(4 * 4 * 4);
    for (std::size_t i = 0; i < raw_words.size(); i += 4) {
        raw_words[i + 0] = static_cast<std::byte>((packed_e5 >> 0U) & 0xFFU);
        raw_words[i + 1] = static_cast<std::byte>((packed_e5 >> 8U) & 0xFFU);
        raw_words[i + 2] = static_cast<std::byte>((packed_e5 >> 16U) & 0xFFU);
        raw_words[i + 3] = static_cast<std::byte>((packed_e5 >> 24U) & 0xFFU);
    }
    device.upload(uav_twin, raw_words);
    const auto rgb9e5_view = device.create_texture2d(4, 4, TextureFormat::R9G9B9E5SharedExp);
    device.copy_reinterpret(uav_twin, rgb9e5_view);
    device.blit(rgb9e5_view, rt_4);
    const auto decoded_e5 = device.readback(rt_4);
    require(decoded_e5[0] == std::byte{255} && near_byte(decoded_e5[1], 128) &&
                near_byte(decoded_e5[2], 64) && decoded_e5[3] == std::byte{255},
            "R32Uint->R9G9B9E5SharedExp GPU reinterpret blit mismatch");

    // 4. ID3D12PipelineLibrary PSO cache export and warm reload across Device instances.
    const auto cache_blob = device.export_blit_pipeline_cache();
    if (!cache_blob.empty()) {
        Device warm_device(adapter, cache_blob);
        const auto src2 = warm_device.create_rgba8_texture(4, 4, TextureUsage::Sampled);
        const auto dst2 = warm_device.create_rgba8_texture(4, 4, TextureUsage::RenderTarget);
        std::vector<std::byte> red(4 * 4 * 4, std::byte{0});
        for (std::size_t i = 0; i < red.size(); i += 4) {
            red[i + 0] = std::byte{255};
            red[i + 3] = std::byte{255};
        }
        warm_device.upload(src2, red);
        warm_device.blit(src2, dst2);
        require(warm_device.used_cached_blit_pipeline(),
                "Warm device did not hit exported ID3D12PipelineLibrary PSO cache");
        require(warm_device.readback(dst2) == red, "Warm-cached blit pixels mismatched");
        if (validate) {
            warm_device.check_gpu_validation();
        }
    }

    // Corrupt cache fallback check: must not throw and must still render cleanly.
    const std::array<std::byte, 16> bogus_cache{std::byte{0xDE}, std::byte{0xAD}, std::byte{0xBE}, std::byte{0xEF}};
    Device cold_fallback(adapter, bogus_cache);
    const auto src3 = cold_fallback.create_rgba8_texture(4, 4, TextureUsage::Sampled);
    const auto dst3 = cold_fallback.create_rgba8_texture(4, 4, TextureUsage::RenderTarget);
    std::vector<std::byte> blue(4 * 4 * 4, std::byte{0});
    for (std::size_t i = 0; i < blue.size(); i += 4) {
        blue[i + 2] = std::byte{255};
        blue[i + 3] = std::byte{255};
    }
    cold_fallback.upload(src3, blue);
    cold_fallback.blit(src3, dst3);
    require(!cold_fallback.used_cached_blit_pipeline(), "Corrupt PSO cache unexpectedly reported hit");
    require(cold_fallback.readback(dst3) == blue, "Fallback PSO draw pixels mismatched");
    if (validate) {
        cold_fallback.check_gpu_validation();
    }

    // 5. Native persistent cache: compile and export, recreate the device and hit the stored blob,
    //    then reject a corrupted and a truncated file by recompiling instead of failing.
    {
        namespace fs = std::filesystem;
        const auto cache_dir = fs::temp_directory_path() / "project6_pso_cache_test";
        const auto cache_file = cache_dir / "blit.pso";
        std::error_code ec;
        fs::remove_all(cache_dir, ec);
        project6::rhi::DeviceOptions cache_options;
        cache_options.pipeline_cache_path = cache_file.string();

        std::vector<std::byte> green(4 * 4 * 4, std::byte{0});
        for (std::size_t i = 0; i < green.size(); i += 4) {
            green[i + 1] = std::byte{255};
            green[i + 3] = std::byte{255};
        }
        const auto render_with = [&](Device& target_device) {
            auto source = target_device.create_rgba8_texture(4, 4, TextureUsage::Sampled);
            auto destination = target_device.create_rgba8_texture(4, 4, TextureUsage::RenderTarget);
            target_device.upload(source, green);
            target_device.blit(source, destination);
            return target_device.readback(destination);
        };

        std::vector<std::byte> fresh_pixels;
        project6::rhi::PipelineCacheKey cache_key;
        {
            Device first(adapter, cache_options);
            fresh_pixels = render_with(first);
            const auto stats = first.pipeline_cache_stats();
            cache_key.hash = stats.key;
            require(stats.status == project6::rhi::PipelineCacheStatus::Missing && stats.hits == 0 &&
                        stats.misses == 1 && stats.rebuilds == 0,
                    "A first run must compile fresh from a missing cache file");
            require(stats.stored && stats.blob_bytes > 0,
                    "A fresh compile must be exported to the configured cache path");
            require(fs::exists(cache_file), "The pipeline cache file was not written");
            if (validate) {
                first.check_gpu_validation();
            }
        }
        {
            Device second(adapter, cache_options);
            const auto reloaded_pixels = render_with(second);
            const auto stats = second.pipeline_cache_stats();
            require(stats.status == project6::rhi::PipelineCacheStatus::Loaded && stats.hits == 1 &&
                        stats.misses == 0 && stats.rebuilds == 0,
                    "A recreated device must hit the persisted pipeline cache");
            require(second.used_cached_blit_pipeline(),
                    "The reloaded pipeline flag must report the persisted hit");
            require(reloaded_pixels == fresh_pixels,
                    "A cache-hit device must render exactly the fresh-compile output");
            if (validate) {
                second.check_gpu_validation();
            }
        }
        {
            std::ofstream out(cache_file, std::ios::binary | std::ios::trunc);
            out.write("not-a-pipeline-cache", 20);
        }
        {
            Device third(adapter, cache_options);
            const auto fallback_pixels = render_with(third);
            const auto stats = third.pipeline_cache_stats();
            require(stats.status == project6::rhi::PipelineCacheStatus::Corrupt &&
                        stats.rebuilds == 1 && stats.hits == 0 && stats.misses == 0,
                    "A corrupt cache file must force a rebuild, not a hit");
            require(stats.stored, "A rebuild must overwrite the rejected cache file");
            require(fallback_pixels == fresh_pixels, "Corrupt-blob fallback pixels mismatched");
            if (validate) {
                third.check_gpu_validation();
            }
        }
        {
            std::ifstream in(cache_file, std::ios::binary);
            const std::vector<char> all{std::istreambuf_iterator<char>(in),
                                        std::istreambuf_iterator<char>()};
            require(all.size() > 2U, "The rebuilt cache file is unexpectedly small");
            std::ofstream out(cache_file, std::ios::binary | std::ios::trunc);
            out.write(all.data(), static_cast<std::streamsize>(all.size() / 2U));
        }
        {
            Device fourth(adapter, cache_options);
            const auto fallback_pixels = render_with(fourth);
            const auto stats = fourth.pipeline_cache_stats();
            require(stats.status == project6::rhi::PipelineCacheStatus::Corrupt &&
                        stats.rebuilds == 1 && stats.hits == 0,
                    "A truncated cache file must force a rebuild");
            require(fallback_pixels == fresh_pixels, "Truncated-blob fallback pixels mismatched");
            if (validate) {
                fourth.check_gpu_validation();
            }
        }
        {
            Device fifth(adapter, cache_options);
            const auto repaired_pixels = render_with(fifth);
            const auto stats = fifth.pipeline_cache_stats();
            require(stats.hits == 1 && stats.misses == 0 && stats.rebuilds == 0,
                    "The cache repaired by the rebuild must load on the next device");
            require(repaired_pixels == fresh_pixels, "Repaired-cache pixels mismatched");
            if (validate) {
                fifth.check_gpu_validation();
            }
        }
        {
            const std::array invalid_native{std::byte{0xff}, std::byte{0x16}, std::byte{0x12}, std::byte{0x34}};
            require(project6::rhi::store_pipeline_cache_file(cache_file, cache_key, invalid_native),
                    "Could not write the invalid native cache payload");
            require(project6::rhi::load_pipeline_cache_file(cache_file, cache_key).status ==
                        project6::rhi::PipelineCacheStatus::Loaded,
                    "The invalid native payload must pass envelope validation");
            Device rejected(adapter, cache_options);
            require(render_with(rejected) == fresh_pixels, "Native cache rejection changed the pixels");
            const auto stats = rejected.pipeline_cache_stats();
            require(stats.status == project6::rhi::PipelineCacheStatus::Corrupt && stats.rebuilds == 1 &&
                        stats.hits == 0 && stats.stored,
                    "Native cache rejection must rebuild and repair the disk entry once");
            Device repaired(adapter, cache_options);
            require(render_with(repaired) == fresh_pixels && repaired.pipeline_cache_stats().hits == 1 &&
                        repaired.pipeline_cache_stats().rebuilds == 0,
                    "The next device must hit the repaired native cache");
        }
        fs::remove_all(cache_dir, ec);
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
        test_depth_twin_reinterpret_and_pso_cache(device, adapter, validate);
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

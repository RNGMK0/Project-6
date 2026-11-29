#include "project6/rhi.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using project6::rhi::Adapter;
using project6::rhi::Device;
using project6::rhi::TextureUsage;
using Clock = std::chrono::steady_clock;

constexpr std::uint32_t width = 1920;
constexpr std::uint32_t height = 1080;
constexpr std::uint32_t warmup_draws = 4;
constexpr std::size_t rgba_pixel_bytes = 4;
constexpr auto usage = "Usage: rhi_blit_stress [--warp | --hardware] [batches] [draws_per_batch] [--gpu-timing]\n";

struct Options {
    Adapter adapter = Adapter::Warp;
    std::uint32_t batches = 8;
    std::uint32_t draws_per_batch = 8;
    bool gpu_timing = false;
};

std::uint32_t positive_count(std::string_view argument) {
    std::uint32_t count{};
    const auto end = argument.data() + argument.size();
    const auto parsed = std::from_chars(argument.data(), end, count);
    if (parsed.ec != std::errc{} || parsed.ptr != end || count == 0) {
        throw std::invalid_argument("Batch and draw counts must be positive 32-bit integers");
    }
    return count;
}

Options read_options(int argc, char** argv) {
    Options options;
    if (argc > 1 && std::string_view(argv[argc - 1]) == "--gpu-timing") {
        options.gpu_timing = true;
        --argc;
    }
    int index = 1;
    if (index < argc) {
        const std::string_view adapter(argv[index]);
        if (adapter == "--warp" || adapter == "--hardware") {
            options.adapter = adapter == "--warp" ? Adapter::Warp : Adapter::Hardware;
            ++index;
        }
    }
    if (argc - index > 2) {
        throw std::invalid_argument("Too many arguments");
    }
    if (index < argc) {
        options.batches = positive_count(argv[index++]);
    }
    if (index < argc) {
        options.draws_per_batch = positive_count(argv[index]);
    }
    return options;
}

double milliseconds(Clock::duration duration) {
    return std::chrono::duration<double, std::milli>(duration).count();
}

void report_quantiles(const wchar_t* label, std::vector<double>& times) {
    std::sort(times.begin(), times.end());
    const auto at = [&](double fraction) {
        const auto rank = static_cast<std::size_t>(std::ceil(fraction * static_cast<double>(times.size())));
        return times[rank - 1];
    };
    std::wcout << label << L" (ms, nearest rank) p50=" << at(0.50) << L" p95=" << at(0.95)
               << L" p99=" << at(0.99) << L'\n';
}

void report_local_memory(const Device& device, const wchar_t* sample) {
    try {
        const auto memory = device.local_video_memory();
        std::wcout << L"DXGI local memory " << sample << L" usage=" << memory.usage_bytes
                   << L" bytes, budget=" << memory.budget_bytes << L" bytes\n";
    } catch (const std::runtime_error& error) {
        std::wcout << L"DXGI local memory " << sample << L" unavailable\n";
        std::cerr << error.what() << '\n';
    }
}

void run(const Options& options) {
    std::vector<double> submission_times;
    std::vector<double> completion_times;
    submission_times.reserve(options.batches);
    completion_times.reserve(options.batches);

    const Device device(options.adapter);
    if (options.gpu_timing) {
        device.enable_blit_gpu_timing();
    }
    const auto& info = device.adapter_info();
    std::wcout << L"Adapter " << info.name << L" (PCI " << std::hex << info.vendor_id << L':' << info.device_id
               << L", LUID 0x" << info.luid << std::dec << L", dedicated VRAM "
               << info.dedicated_video_memory << L" bytes)\n";

    const auto first = device.create_rgba8_texture(width, height, TextureUsage::RenderTarget);
    const auto second = device.create_rgba8_texture(width, height, TextureUsage::RenderTarget);
    std::vector<std::byte> expected(width * height * rgba_pixel_bytes);
    for (std::size_t i = 0; i < expected.size(); ++i) {
        expected[i] = static_cast<std::byte>((i * 37 + i / (width * rgba_pixel_bytes)) % 256);
    }
    device.upload(first, expected);

    const auto* source = &first;
    const auto* target = &second;
    const auto enqueue = [&](std::uint32_t draws) {
        for (std::uint32_t draw = 0; draw < draws; ++draw) {
            device.blit(*source, *target);
            std::swap(source, target);
        }
    };

    enqueue(warmup_draws);
    device.wait_idle();
    if (options.gpu_timing && device.take_blit_gpu_timing().draw_count != warmup_draws) {
        throw std::runtime_error("D3D12 did not return a timestamp pair for each warmup draw");
    }
    // The readback must reflect a measured draw even if the warmup succeeded.
    for (auto& byte : expected) {
        byte ^= std::byte{0xff};
    }
    device.upload(*source, expected);
    report_local_memory(device, L"after warmup");

    for (std::uint32_t batch = 0; batch < options.batches; ++batch) {
        const auto begin = Clock::now();
        enqueue(options.draws_per_batch);
        const auto submitted = Clock::now();
        device.wait_idle();
        const auto completed = Clock::now();
        submission_times.push_back(milliseconds(submitted - begin));
        completion_times.push_back(milliseconds(completed - begin));
    }

    report_local_memory(device, L"after measured batches");
    if (device.readback(first) != expected || device.readback(second) != expected) {
        throw std::runtime_error("A 1080p ping-pong texture differs from the uploaded RGBA8 image");
    }

    const auto total_draws = static_cast<std::uint64_t>(options.batches) * options.draws_per_batch;
    const auto total_ms = std::accumulate(completion_times.begin(), completion_times.end(), 0.0);
    std::wcout << L"Synthetic D3D12 " << width << L'x' << height << L" RGBA8 ping-pong, warmup draws="
               << warmup_draws << L", batches=" << options.batches
               << L", draws per batch=" << options.draws_per_batch << L'\n'
               << std::fixed << std::setprecision(3);
    report_quantiles(L"CPU enqueue batches, including descriptor-slot waits", submission_times);
    report_quantiles(L"CPU batches through queue completion", completion_times);
    if (options.gpu_timing) {
        const auto gpu = device.take_blit_gpu_timing();
        if (gpu.draw_count != total_draws || gpu.total_milliseconds <= 0.0 ||
            device.take_blit_gpu_timing().draw_count != 0) {
            throw std::runtime_error("D3D12 blit GPU timing did not match the measured draws");
        }
        std::wcout << L"GPU timestamp intervals around " << gpu.draw_count << L" draws and barriers total "
                   << gpu.total_milliseconds << L" ms (mean "
                   << gpu.total_milliseconds * 1000.0 / static_cast<double>(gpu.draw_count) << L" us per blit)\n";
    }
    std::wcout << L"Completed " << total_draws << L" measured blits in " << total_ms << L" ms, "
               << static_cast<double>(total_draws) * 1000.0 / total_ms << L" synthetic blits/second\n"
               << L"Verified all " << expected.size() * 2 << L" readback bytes across both textures\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
        std::cout << usage;
        return 0;
    }

    Options options;
    try {
        options = read_options(argc, argv);
    } catch (const std::invalid_argument& error) {
        std::cerr << error.what() << '\n' << usage;
        return 2;
    }

    try {
        run(options);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

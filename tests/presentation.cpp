#include "project6/rhi.hpp"

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace {

using project6::rhi::Adapter;
using project6::rhi::Device;
using project6::rhi::PresentStatus;
using project6::rhi::TextureFormat;

constexpr std::uint32_t width = 160;
constexpr std::uint32_t height = 96;
constexpr std::uint32_t frame_count = 5;
constexpr std::size_t bytes_per_pixel = 4;
constexpr auto usage = "Usage: rhi_presentation_test [--warp | --hardware] [--validate] [--hidden | --require-visible]\n";

struct Options {
    Adapter adapter = Adapter::Warp;
    bool validate = false;
    bool hidden = false;
    bool require_visible = false;
};

Options read_options(int argc, char** argv) {
    Options options;
    bool selected_adapter = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (!selected_adapter && (arg == "--warp" || arg == "--hardware")) {
            options.adapter = arg == "--warp" ? Adapter::Warp : Adapter::Hardware;
            selected_adapter = true;
        } else if (arg == "--validate") {
            options.validate = true;
        } else if (arg == "--hidden") {
            options.hidden = true;
        } else if (arg == "--require-visible") {
            options.require_visible = true;
        } else {
            throw std::invalid_argument("Invalid option or multiple adapters selected");
        }
    }
    if (options.hidden && options.require_visible) {
        throw std::invalid_argument("Select either --hidden or --require-visible");
    }
    return options;
}

[[noreturn]] void window_error(const char* operation, DWORD error = GetLastError()) {
    throw std::system_error(static_cast<int>(error), std::system_category(), operation);
}

class SmokeWindow {
public:
    SmokeWindow() {
        constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
        constexpr DWORD extended_style = WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
        RECT bounds{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
        if (!AdjustWindowRectEx(&bounds, style, FALSE, extended_style)) {
            window_error("Calculate smoke window bounds");
        }

        WNDCLASSW desc{};
        desc.lpfnWndProc = DefWindowProcW;
        desc.hInstance = instance_;
        desc.lpszClassName = class_name;
        if (!RegisterClassW(&desc)) {
            window_error("Register smoke window class");
        }
        handle_ = CreateWindowExW(extended_style, class_name, L"Project 6 presentation smoke test", style,
            CW_USEDEFAULT, CW_USEDEFAULT, bounds.right - bounds.left, bounds.bottom - bounds.top,
            nullptr, nullptr, instance_, nullptr);
        if (!handle_) {
            const auto error = GetLastError();
            UnregisterClassW(class_name, instance_);
            window_error("Create smoke window", error);
        }
    }

    SmokeWindow(const SmokeWindow&) = delete;
    SmokeWindow& operator=(const SmokeWindow&) = delete;

    ~SmokeWindow() {
        DestroyWindow(handle_);
        UnregisterClassW(class_name, instance_);
    }

    [[nodiscard]] HWND get() const noexcept { return handle_; }
    [[nodiscard]] bool visible() const noexcept { return IsWindowVisible(handle_) != FALSE; }

    void show() const {
        ShowWindow(handle_, SW_SHOWNOACTIVATE);
        pump_messages();
    }

    void pump_messages() const {
        MSG message{};
        while (PeekMessageW(&message, handle_, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (!IsWindow(handle_)) {
            throw std::runtime_error("The presentation smoke window closed during the test");
        }
    }

private:
    static constexpr wchar_t class_name[] = L"Project6PresentationSmokeWindow";
    HINSTANCE instance_ = GetModuleHandleW(nullptr);
    HWND handle_ = nullptr;
};

template<typename Operation>
void rejects_invalid_argument(Operation operation, const char* message) {
    try {
        operation();
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error(message);
}

void fill_frame(std::vector<std::byte>& pixels, std::uint32_t frame) {
    for (std::uint32_t y = 0; y < height; ++y) {
        for (std::uint32_t x = 0; x < width; ++x) {
            const auto i = (y * width + x) * bytes_per_pixel;
            pixels[i] = static_cast<std::byte>((x * 7 + frame * 47) % 256);
            pixels[i + 1] = static_cast<std::byte>((y * 5 + frame * 31) % 256);
            pixels[i + 2] = static_cast<std::byte>(((x ^ y) * 13 + frame * 19) % 256);
            pixels[i + 3] = std::byte{0xff};
        }
    }
}

void verify(const Options& options) {
    if (options.validate) {
        Device::enable_gpu_validation();
    }
    const SmokeWindow window;
    if (!options.hidden) {
        window.show();
    }
    const Device device(options.adapter);
    const Device other(options.adapter);
    rejects_invalid_argument([&] { (void)device.create_window_surface(nullptr, width, height); },
                             "Created a surface without a live window");
    rejects_invalid_argument([&] { (void)device.create_window_surface(window.get(), 0, height); },
                             "Created a surface with a zero dimension");
    auto initial_surface = device.create_window_surface(window.get(), width, height);
    const auto surface = std::move(initial_surface);
    const auto source = device.create_rgba8_texture(width, height);
    const auto wrong_extent = device.create_rgba8_texture(width - 1, height);
    const auto wrong_format = device.create_texture2d(width, height, TextureFormat::Rgba8Srgb);
    const auto foreign_source = other.create_rgba8_texture(width, height);

    rejects_invalid_argument([&] { (void)device.present(initial_surface, source); },
                             "Presentation accepted a moved-from surface");
    rejects_invalid_argument([&] { (void)device.present(surface, wrong_extent); },
                             "Presentation accepted a source of the wrong size");
    rejects_invalid_argument([&] { (void)device.present(surface, wrong_format); },
                             "Presentation accepted a source of the wrong format");
    rejects_invalid_argument([&] { (void)device.present(surface, foreign_source); },
                             "Presentation accepted a texture from another device");
    rejects_invalid_argument([&] { (void)other.present(surface, foreign_source); },
                             "Presentation accepted a surface from another device");
    rejects_invalid_argument([&] { (void)device.present(surface, source, 5); },
                             "Presentation accepted sync interval 5");

    std::vector<std::byte> pixels(width * height * bytes_per_pixel);
    std::uint32_t submitted = 0;
    std::uint32_t occluded = 0;
    for (std::uint32_t frame = 0; frame < frame_count; ++frame) {
        window.pump_messages();
        fill_frame(pixels, frame);
        device.upload(source, pixels);
        const auto status = frame == 0 ? device.present(surface, source) : device.present(surface, source, 0);
        switch (status) {
        case PresentStatus::Submitted:
            ++submitted;
            break;
        case PresentStatus::Occluded:
            ++occluded;
            break;
        }
    }
    device.wait_idle();
    if (submitted + occluded != frame_count) {
        throw std::runtime_error("Unexpected presentation status");
    }
    if (options.validate) {
        device.check_gpu_validation();
        other.check_gpu_validation();
    }
    std::wcout << L"Native " << width << L'x' << height << L" presentation on " << device.adapter_name()
               << L", submitted=" << submitted << L", occluded=" << occluded << L'\n';
    if (options.require_visible && (!window.visible() || submitted == 0)) {
        throw std::runtime_error("The visible presentation run did not submit a frame");
    }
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
        verify(options);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

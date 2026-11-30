#include "project6/pe_imports.hpp"
#include "project6/rage_runtime.hpp"
#include "project6/windows_app_state.hpp"
#include "project6/windows_game_input.hpp"
#include "project6/windows_storage.hpp"
#include "read_image.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <iostream>
#include <memory>

namespace {

using namespace project6::rage_runtime;
using namespace project6::windows_host;

struct Provider {
    std::string_view module;
    std::string_view evidence;
    std::string_view windows_candidate;
    std::string_view disposition;
};

constexpr std::array providers{
    Provider{"d3d12_xs.dll", "Static device-initializer call at 0x24785b7. Live timing unknown.",
             "D3D12CreateDevice and D3D12 queue/resource APIs", "Native renderer fixtures. Xbox provider unresolved."},
    Provider{"xg_xs.dll", "Static texture layout and CPU tiling call sites. Startup order unknown.",
             "D3D12 GetCopyableFootprints for linear transfers plus Project 6 tiling conversion",
             "Conversion supported in fixtures. Xbox provider unresolved."},
    Provider{"xmem.dll", "Static memory calls and renderer pool initialization. Live timing unknown.",
             "VirtualAlloc and D3D12 placed resources",
             "Native memory bridge tested independently. Xbox provider unresolved."},
    Provider{"acphal.dll", "Static audio coprocessor imports. Startup calls unverified.",
             "XAudio2 or WASAPI for host audio output", "Xbox contexts and address mapping unverified."},
    Provider{"xapu.dll", "Static audio command queue imports. Startup calls unverified.",
             "XAudio2 source voices for host audio submission", "Xbox command and result contract unverified."},
    Provider{"chad.dll", "Static audio DSP imports. Startup calls unverified.",
             "XAudio2 effects for host DSP", "Xbox DSP stream contract unverified."},
    Provider{"xcrdapi.dll", "Static factory caller at 0x141d8e4d0 requests a 32 MiB staging buffer. Live timing unknown.",
             "DirectStorage IDStorageFactory and SetStagingBufferSize",
             "Factory IID and staging call slice verified statically. Host storage check available. Guest binding unresolved."},
    Provider{"gameinput.dll", "Static ordinal 1 import. Startup call and Xbox interface version unverified.",
             "Windows SDK GameInputCreate and IGameInput", "Named Windows adapter implemented. Xbox ordinal binding unverified."},
    Provider{"api-ms-win-core-psm-appnotify-l1-1-0.dll", "Static app state registration imports. Startup calls unverified.",
             "Windows RegisterAppStateChangeNotification and its paired unregister",
             "Desktop registration adapter implemented. Delivery in the title remains unverified."},
    Provider{"api-ms-win-core-psm-appnotify-l1-1-1.dll", "Static constrained-state registration imports. Startup calls unverified.",
             "Desktop app state notifications cover suspend and resume",
             "Constrained-state semantics remain unverified."},
};

std::string lowercase(std::string value) {
    std::ranges::transform(value, value.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    return value;
}

int preflight(const std::filesystem::path& image) {
    // Keep the checked file stable across the non-executing probe and import read.
    const HANDLE opened = CreateFileW(image.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (opened == INVALID_HANDLE_VALUE) throw std::runtime_error("Could not open the title image");
    const std::unique_ptr<void, decltype(&CloseHandle)> image_lock(opened, CloseHandle);
    ProbeReport build{};
    const auto status = p6_rage_probe_mapped_file_v1(image.c_str(), &build);
    if (status != ProbeStatus::Verified) {
        std::cerr << "Title preflight rejected this image. Probe status " << static_cast<unsigned>(status)
                  << ", SHA-256 " << build.sha256 << '\n';
        return 1;
    }

    std::array<wchar_t, MAX_PATH> directory{};
    const auto length = GetWindowsDirectoryW(directory.data(), static_cast<UINT>(directory.size()));
    if (length == 0 || length >= directory.size()) throw std::runtime_error("Could not determine Windows directory");
    const std::filesystem::path windows(directory.data());
    const std::array roots{std::filesystem::absolute(image).parent_path(), windows / L"System32", windows / L"SysWOW64"};

    const auto imports = project6::inspection::inventory_pe_imports(read_image(image));
    std::cout << "Verified title SHA-256 " << build.sha256 << '\n'
              << "Mapped without execution. " << build.checked_loaded_entries << " function prefixes and "
              << build.renderer_globals << " renderer locations verified.\n";
    unsigned absent_static_providers = 0;
    for (const auto& provider : providers) {
        const bool api_set = provider.module.starts_with("api-ms-");
        const auto count = std::ranges::count_if(roots, [&](const auto& root) {
            return std::filesystem::is_regular_file(root / provider.module);
        });
        const auto presence = api_set ? "Windows API set" : (count == 0 ? "missing from inspected roots" : "file present");
        std::cout << '\n' << provider.module << " (" << presence
                  << ")\n  Evidence: " << provider.evidence << "\n  Windows capability: " << provider.windows_candidate
                  << "\n  Disposition: " << provider.disposition << "\n  Imports:\n";
        bool has_static_import = false;
        for (const auto& entry : imports.imports) {
            if (lowercase(entry.module) != provider.module) continue;
            has_static_import |= !entry.delay_loaded;
            std::cout << "    " << (entry.delay_loaded ? "delay" : "static") << ' ';
            if (entry.ordinal) std::cout << '#' << *entry.ordinal;
            else std::cout << entry.name;
            std::cout << '\n';
        }
        if (!api_set && count == 0 && has_static_import) ++absent_static_providers;
    }
    std::cout << "\nStartup blocked. " << absent_static_providers
              << " static providers are absent from the inspected roots.\n";
    if (absent_static_providers != 0) {
        std::cout << "Provider resolution is the first demonstrated dependency failure in this preflight.\n";
    }
    std::cout << "DLL load order and provider initialization remain unverified by this preflight.\n"
              << "The next live result requires an authorized host with the original entitlement, "
                 "verified provider resolution, and cooperative renderer callbacks.\n";
    return 3;
}

void CALLBACK on_app_state(BOOLEAN, void*) {}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        if (argc == 3 && std::wstring_view(argv[1]) == L"--preflight") return preflight(argv[2]);
        if (argc == 3 && std::wstring_view(argv[1]) == L"--storage-check") {
            auto dll = std::filesystem::path(argv[2]);
            StorageFactoryPtr factory;
            const HRESULT opened = acquire_scarlett_storage_factory(
                &scarlett_storage_factory_iid, &factory, open_windows_storage_factory, &dll);
            if (FAILED(opened)) {
                std::cerr << "Windows DirectStorage factory acquisition failed. HRESULT 0x" << std::hex
                          << static_cast<std::uint32_t>(opened) << '\n';
                return 1;
            }
            const HRESULT staged = factory->set_staging_buffer_size(scarlett_startup_staging_bytes);
            if (FAILED(staged)) {
                std::cerr << "Windows DirectStorage staging request failed. HRESULT 0x" << std::hex
                          << static_cast<std::uint32_t>(staged) << '\n';
                return 1;
            }
            std::cout << "Windows DirectStorage factory accepted the 32 MiB staging request.\n";
            return 0;
        }
        if (argc == 2 && std::wstring_view(argv[1]) == L"--input-check") {
            GameInputAdapter input;
            GamepadState state{};
            const auto report = input.current_gamepad(state);
            if (report.status == InputStatus::Ready || report.status == InputStatus::NoReading) {
                std::cout << (report.status == InputStatus::Ready ? "Windows GameInput gamepad reading acquired\n" :
                              "Windows GameInput is ready. No gamepad reading is available.\n");
                return 0;
            }
            std::cerr << "Windows GameInput unavailable. Status " << static_cast<int>(report.status)
                      << ", native code 0x" << std::hex << static_cast<std::uint32_t>(report.native_code) << '\n';
            return 1;
        }
        if (argc == 2 && std::wstring_view(argv[1]) == L"--app-state-check") {
            AppStateSubscription invalid(nullptr, nullptr);
            if (invalid.status() != ERROR_INVALID_PARAMETER) return 1;
            for (int attempt = 0; attempt < 2; ++attempt) {
                AppStateSubscription subscription(on_app_state, nullptr);
                if (subscription.status() != ERROR_SUCCESS) {
                    std::cerr << "Windows app state registration failed. Win32 code " << subscription.status() << '\n';
                    return 1;
                }
            }
            std::cout << "Windows app state registration, cleanup, and reopen passed.\n";
            return 0;
        }
        std::cerr << "Usage: p6_windows_host --preflight <image.exe> | --input-check | --app-state-check"
                     " | --storage-check <absolute-path-to-dstorage.dll>\n";
        return 2;
    } catch (const std::exception& error) {
        std::cerr << "Windows host: " << error.what() << '\n';
        return 1;
    }
}

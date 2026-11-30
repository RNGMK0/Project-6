#include "project6/pe_imports.hpp"
#include "read_image.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <iostream>
#include <unordered_map>

namespace {

using namespace project6::inspection;

struct Candidate {
    std::string description = "-";
    std::optional<PeExportInventory> exports;
    // Presence of a resolvable API-set export can be checked through the
    // system module handle, which stays live for the census.
    HMODULE api_set = nullptr;

    Candidate() = default;
    Candidate(const Candidate&) = delete;
    Candidate& operator=(const Candidate&) = delete;
    ~Candidate() { if (api_set) FreeLibrary(api_set); }
};

bool module_basename(std::string_view name) {
    return name.ends_with(".dll") && name.size() > 4 && std::ranges::all_of(name, [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.';
    });
}

std::filesystem::path system_directory(std::uint16_t machine) {
    std::array<wchar_t, MAX_PATH> path{};
    const auto size = machine == IMAGE_FILE_MACHINE_I386
        ? GetSystemWow64DirectoryW(path.data(), static_cast<UINT>(path.size()))
        : GetSystemDirectoryW(path.data(), static_cast<UINT>(path.size()));
    if (size == 0 || size >= path.size()) throw std::runtime_error("Could not locate the Windows provider directory");
    return path.data();
}

void inspect_candidate(Candidate& candidate, const std::string& name, std::uint16_t machine,
                       const std::filesystem::path& app, const std::filesystem::path& system) {
    if (!module_basename(name)) return;
    if (name.starts_with("api-ms-") || name.starts_with("ext-ms-")) {
        // Only Windows API sets enter the native loader. App-local binaries
        // below are scanned as files and their initialization never runs.
        if (machine != IMAGE_FILE_MACHINE_AMD64) return;
        const std::wstring wide(name.begin(), name.end());
        candidate.api_set = LoadLibraryExW(wide.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!candidate.api_set) return;
        candidate.description = "Windows API set " + name;
        std::array<wchar_t, MAX_PATH> path{};
        const auto length = GetModuleFileNameW(candidate.api_set, path.data(), static_cast<DWORD>(path.size()));
        if (length > 0 && length < path.size()) {
            candidate.description += " -> " + std::filesystem::path(path.data()).filename().string();
        }
        return;
    }

    for (const auto& root : {app, system}) {
        const auto path = root / name;
        if (!std::filesystem::is_regular_file(path)) continue;
        candidate.description = (root == app ? "title directory " : "Windows system directory ") + name;
        try {
            auto exports = inventory_pe_exports(read_image(path));
            if (exports.machine == machine) candidate.exports = std::move(exports);
            else candidate.description += " (different PE machine)";
        } catch (const std::runtime_error&) {
            candidate.description += " (export table unavailable)";
        }
        return;
    }
}

std::string_view status_name(ImportAvailability status) {
    switch (status) {
    case ImportAvailability::Verified: return "verified";
    case ImportAvailability::ExportUnverified: return "export found but compatibility unverified";
    case ImportAvailability::Missing: return "missing";
    }
    return "missing";
}

// The host's owned registration fixture verifies this Windows ABI. A path
// that only matches an export name or ordinal stays unverified.
bool verified_windows_contract(const std::string& module, const PeImport& symbol) {
    return module == "api-ms-win-core-psm-appnotify-l1-1-0.dll" && !symbol.ordinal &&
           (symbol.name == "RegisterAppStateChangeNotification" || symbol.name == "UnregisterAppStateChangeNotification");
}

} // namespace

int print_windows_import_census(const std::filesystem::path& path, const PeImportInventory& inventory) {
    const auto app = std::filesystem::absolute(path).parent_path();
    const auto system = system_directory(inventory.machine);
    std::unordered_map<std::string, Candidate> candidates;
    std::cout << "module\tload\tsymbol\tcandidate\tstatus\n";
    for (const auto& symbol : inventory.imports) {
        auto module = symbol.module;
        std::ranges::transform(module, module.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const auto [found, inserted] = candidates.try_emplace(module);
        auto& candidate = found->second;
        if (inserted) inspect_candidate(candidate, module, inventory.machine, app, system);
        auto status = classify_pe_import(symbol, candidate.exports ? &*candidate.exports : nullptr, false);
        if (candidate.api_set) {
            const auto name = symbol.ordinal ? MAKEINTRESOURCEA(*symbol.ordinal) : symbol.name.c_str();
            if (GetProcAddress(candidate.api_set, name)) {
                status = verified_windows_contract(module, symbol) ? ImportAvailability::Verified :
                    ImportAvailability::ExportUnverified;
            }
        }
        std::cout << symbol.module << '\t' << (symbol.delay_loaded ? "delay" : "regular") << '\t';
        if (symbol.ordinal) std::cout << '#' << *symbol.ordinal;
        else std::cout << symbol.name;
        std::cout << '\t' << candidate.description << '\t' << status_name(status) << '\n';
    }
    return std::cout ? 0 : 1;
}

#include "project6/rage_runtime.hpp"

#include <iomanip>
#include <iostream>
#include <string_view>

namespace {
using namespace project6::rage_runtime;

bool self_test(const wchar_t* own_executable) {
    ProbeReport report{};
    report.code_entries = 99;
    if (p6_rage_probe_file_v1(nullptr, &report) != ProbeStatus::InvalidArgument || report.code_entries != 0 ||
        p6_rage_probe_file_v1(own_executable, &report) != ProbeStatus::WrongBuild ||
        p6_rage_probe_mapped_file_v1(own_executable, &report) != ProbeStatus::WrongBuild ||
        p6_rage_probe_current_process_v1(&report) != ProbeStatus::WrongBuild ||
        p6_rage_probe_current_process_v1(nullptr) != ProbeStatus::InvalidArgument) return false;
    return report.file_bytes > 0 && report.code_entries == 0 && report.checked_loaded_entries == 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    const auto mode = argc >= 2 ? std::wstring_view(argv[1]) : std::wstring_view{};
    ProbeReport report{};
    ProbeStatus status{};
    if (argc == 2 && mode == L"--self-test") {
        if (!self_test(argv[0])) {
            std::cerr << "Passive runtime accepted an invalid or unrelated image\n";
            return 1;
        }
        return 0;
    }
    if (argc == 2 && mode == L"--current-process") {
        status = p6_rage_probe_current_process_v1(&report);
    } else if (argc == 3 && mode == L"--map-image") {
        status = p6_rage_probe_mapped_file_v1(argv[2], &report);
    } else if (argc == 2 && !mode.starts_with(L"--")) {
        status = p6_rage_probe_file_v1(argv[1], &report);
    } else {
        std::cerr << "Usage: p6_rage_probe [--map-image] <image.exe> | --current-process\n";
        return 64;
    }
    std::cout << "status=" << static_cast<unsigned>(status) << " file_bytes=" << report.file_bytes
              << std::hex << " base=0x" << report.preferred_base << " timestamp=0x" << report.timestamp
              << " image_size=0x" << report.image_size << " failed_rva=0x" << report.failed_rva << std::dec
              << " sha256=" << report.sha256 << " code_entries=" << report.code_entries
              << " renderer_globals=" << report.renderer_globals
              << " mapped_entries=" << report.checked_loaded_entries << '\n';
    return static_cast<int>(status);
}

#include "project6/rage_runtime.hpp"
#include "project6/scarlett_rhi_adapter.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <array>
#include <cstddef>
#include <cstring>
#include <span>
#include <string_view>

namespace project6::rage_runtime {
namespace {

using scarlett_abi::ScarlettBuildConstants;
using scarlett_abi::ScarlettHookRvaTable;
using Bytes = std::span<const std::byte>;
constexpr std::uint64_t title_file_bytes = 120181760;
constexpr std::size_t entry_check_bytes = 12;

struct FunctionRange {
    std::uint32_t begin;
    std::uint32_t end;
};

// Bounds independently checked against the pinned image's x64 exception directory.
constexpr std::array boundary{
    FunctionRange{ScarlettHookRvaTable::kSubsystemInit, 0x19f5297},
    FunctionRange{ScarlettHookRvaTable::kDeviceInit, 0x2479682},
    FunctionRange{ScarlettHookRvaTable::kRendererShutdown, 0x248be46},
    FunctionRange{ScarlettHookRvaTable::kGpuPagePoolInit, 0x1e6c4c7},
    FunctionRange{ScarlettHookRvaTable::kBufferCreate, 0x6de5e},
    FunctionRange{ScarlettHookRvaTable::kTextureCreate, 0x193e3d9},
    FunctionRange{ScarlettHookRvaTable::kTexDescToD3D12, 0x4eccd52},
    FunctionRange{ScarlettHookRvaTable::kCpuTileSubresources, 0x16f724f},
    FunctionRange{ScarlettHookRvaTable::kSrvCreate, 0x501f900},
    FunctionRange{ScarlettHookRvaTable::kRootSigLoadFromDxbc, 0xfa0e4d},
    FunctionRange{ScarlettHookRvaTable::kGraphicsPsoCreate, 0x2479f09},
    FunctionRange{ScarlettHookRvaTable::kComputePsoCreate, 0x248004b},
    FunctionRange{ScarlettHookRvaTable::kShaderDecompressDce7, 0x5118a18},
    FunctionRange{ScarlettHookRvaTable::kDrawCtxFlush, 0x33cb5},
    FunctionRange{0x32130, 0x3251d}, // Draw root argument binding.
    FunctionRange{0x188430, 0x18857d}, // Command-list pool acquisition.
    FunctionRange{ScarlettHookRvaTable::kBarrierRequest, 0x4dbd6b5},
    FunctionRange{ScarlettHookRvaTable::kGpuSubmitThread, 0x2482653},
    FunctionRange{0x5861b40, 0x5861b98}, // RenderCtx constructor.
    FunctionRange{0x55ac630, 0x55acc5e}, // Compact root signature decoder.
};

constexpr std::array<std::uint32_t, 8> globals{
    ScarlettHookRvaTable::kPoolCpuBaseGlobal,
    ScarlettHookRvaTable::kPoolCpuSpanGlobal,
    ScarlettHookRvaTable::kPoolGpuBaseGlobal,
    0x75df048, // Renderer device pointer.
    0x75e7360, // Command list tracking storage.
    0x75e73b0, // Descriptor base used by root argument binding.
    0x75e7760, // Root signature cache tree.
    0xa943ac0, // Resource state table.
};

struct FileView {
    HANDLE file = INVALID_HANDLE_VALUE;
    HANDLE mapping = nullptr;
    const std::byte* data = nullptr;
    HANDLE image_mapping = nullptr;
    const void* image_data = nullptr;

    ~FileView() {
        if (image_data) UnmapViewOfFile(image_data);
        if (image_mapping) CloseHandle(image_mapping);
        if (data) UnmapViewOfFile(data);
        if (mapping) CloseHandle(mapping);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }
};

template <typename T>
bool read(Bytes bytes, std::size_t offset, T& value) noexcept {
    if (offset > bytes.size() || sizeof(T) > bytes.size() - offset) return false;
    std::memcpy(&value, bytes.data() + offset, sizeof(T));
    return true;
}

bool read_headers(Bytes bytes, IMAGE_NT_HEADERS64& nt, std::size_t& sections) noexcept {
    IMAGE_DOS_HEADER dos{};
    if (!read(bytes, 0, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0) return false;
    const auto offset = static_cast<std::size_t>(dos.e_lfanew);
    if (!read(bytes, offset, nt) || nt.Signature != IMAGE_NT_SIGNATURE ||
        nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 || nt.FileHeader.NumberOfSections == 0 ||
        nt.FileHeader.SizeOfOptionalHeader != sizeof(IMAGE_OPTIONAL_HEADER64) ||
        nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
        nt.OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXCEPTION) return false;
    sections = offset + sizeof(nt);
    return sizeof(IMAGE_SECTION_HEADER) * nt.FileHeader.NumberOfSections <= bytes.size() - sections;
}

bool matches_headers(const IMAGE_NT_HEADERS64& nt) noexcept {
    return nt.FileHeader.TimeDateStamp == ScarlettBuildConstants::kTimeDateStamp &&
           nt.OptionalHeader.ImageBase == ScarlettBuildConstants::kImageBase &&
           nt.OptionalHeader.SizeOfImage == ScarlettBuildConstants::kImageSize;
}

struct Image {
    Bytes file;
    IMAGE_NT_HEADERS64 nt{};
    std::size_t sections = 0;

    bool section(std::uint32_t rva, std::uint32_t count, DWORD flags, IMAGE_SECTION_HEADER& result) const noexcept {
        if (rva >= nt.OptionalHeader.SizeOfImage || count > nt.OptionalHeader.SizeOfImage - rva) return false;
        for (std::size_t i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
            IMAGE_SECTION_HEADER entry{};
            if (!read(file, sections + i * sizeof(entry), entry)) return false;
            if (rva < entry.VirtualAddress || (entry.Characteristics & flags) != flags) continue;
            const auto offset = rva - entry.VirtualAddress;
            if (offset <= entry.Misc.VirtualSize && count <= entry.Misc.VirtualSize - offset) {
                result = entry;
                return true;
            }
        }
        return false;
    }

    Bytes backed(std::uint32_t rva, std::uint32_t count, DWORD flags) const noexcept {
        IMAGE_SECTION_HEADER entry{};
        if (!section(rva, count, flags, entry)) return {};
        const auto offset = rva - entry.VirtualAddress;
        const auto file_offset = static_cast<std::uint64_t>(entry.PointerToRawData) + offset;
        if (offset > entry.SizeOfRawData || count > entry.SizeOfRawData - offset ||
            file_offset > file.size() || count > file.size() - file_offset) return {};
        return file.subspan(static_cast<std::size_t>(file_offset), count);
    }
};

struct UnwindEntry {
    std::uint32_t begin, end, unwind;
};

bool has_unwind_entry(Bytes entries, FunctionRange expected) noexcept {
    std::size_t first = 0;
    std::size_t last = entries.size() / sizeof(UnwindEntry);
    while (first < last) {
        const auto mid = first + (last - first) / 2;
        UnwindEntry entry{};
        if (!read(entries, mid * sizeof(entry), entry)) return false;
        if (entry.begin == expected.begin) return entry.end == expected.end && entry.unwind != 0;
        if (entry.begin < expected.begin) first = mid + 1;
        else last = mid;
    }
    return false;
}

bool sha256(Bytes bytes, char (&hex)[65]) noexcept {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return false;
    std::array<UCHAR, 32> digest{};
    const auto status = BCryptHash(algorithm, nullptr, 0,
        reinterpret_cast<PUCHAR>(const_cast<std::byte*>(bytes.data())), static_cast<ULONG>(bytes.size()),
        digest.data(), static_cast<ULONG>(digest.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status < 0) return false;
    constexpr std::string_view alphabet = "0123456789ABCDEF";
    for (std::size_t i = 0; i < digest.size(); ++i) {
        hex[i * 2] = alphabet[digest[i] >> 4];
        hex[i * 2 + 1] = alphabet[digest[i] & 15];
    }
    return true;
}

bool read_loaded(HMODULE module, std::size_t rva, std::span<std::byte> out) noexcept {
    SIZE_T count = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const std::byte*>(module) + rva,
                             out.data(), out.size(), &count) && count == out.size();
}

ProbeStatus probe(const wchar_t* path, HMODULE module, bool map_image, ProbeReport& report) noexcept {
    FileView view;
    view.file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    LARGE_INTEGER length{};
    if (view.file == INVALID_HANDLE_VALUE || !GetFileSizeEx(view.file, &length) || length.QuadPart < 0) {
        return ProbeStatus::FileUnavailable;
    }
    report.file_bytes = static_cast<std::uint64_t>(length.QuadPart);
    if (report.file_bytes != title_file_bytes) return ProbeStatus::WrongBuild;
    view.mapping = CreateFileMappingW(view.file, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!view.mapping) return ProbeStatus::FileUnavailable;
    view.data = static_cast<const std::byte*>(MapViewOfFile(view.mapping, FILE_MAP_READ, 0, 0, 0));
    if (!view.data) return ProbeStatus::FileUnavailable;
    Image image{Bytes{view.data, static_cast<std::size_t>(report.file_bytes)}};
    if (!read_headers(image.file, image.nt, image.sections)) return ProbeStatus::InvalidImage;
    report.timestamp = image.nt.FileHeader.TimeDateStamp;
    report.preferred_base = image.nt.OptionalHeader.ImageBase;
    report.image_size = image.nt.OptionalHeader.SizeOfImage;
    if (!matches_headers(image.nt)) return ProbeStatus::WrongBuild;
    if (!sha256(image.file, report.sha256)) return ProbeStatus::HashUnavailable;
    if (report.sha256 != ScarlettBuildConstants::kSha256) return ProbeStatus::WrongBuild;

    if (map_image) {
        view.image_mapping = CreateFileMappingW(view.file, nullptr, PAGE_READONLY | SEC_IMAGE_NO_EXECUTE, 0, 0, nullptr);
        if (!view.image_mapping) return ProbeStatus::ImageMappingUnavailable;
        view.image_data = MapViewOfFile(view.image_mapping, FILE_MAP_READ, 0, 0, 0);
        if (!view.image_data) return ProbeStatus::ImageMappingUnavailable;
        module = reinterpret_cast<HMODULE>(const_cast<void*>(view.image_data));
    }
    if (module) {
        std::array<std::byte, 4096> header{};
        IMAGE_NT_HEADERS64 nt{};
        std::size_t sections = 0;
        const auto header_size = image.nt.OptionalHeader.SizeOfHeaders;
        if (header_size > header.size()) return ProbeStatus::LoadedImageMismatch;
        const auto bytes = std::span(header).first(header_size);
        if (!read_loaded(module, 0, bytes) || !read_headers(bytes, nt, sections) ||
            nt.FileHeader.TimeDateStamp != image.nt.FileHeader.TimeDateStamp ||
            nt.OptionalHeader.SizeOfImage != image.nt.OptionalHeader.SizeOfImage ||
            nt.OptionalHeader.AddressOfEntryPoint != image.nt.OptionalHeader.AddressOfEntryPoint ||
            nt.FileHeader.NumberOfSections != image.nt.FileHeader.NumberOfSections) {
            return ProbeStatus::LoadedImageMismatch;
        }
    }

    const auto pdata = image.nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    const auto entries = image.backed(pdata.VirtualAddress, pdata.Size, IMAGE_SCN_MEM_READ);
    for (const auto function : boundary) {
        const auto prefix = image.backed(function.begin, static_cast<std::uint32_t>(entry_check_bytes),
                                         IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE);
        if (prefix.empty() || !has_unwind_entry(entries, function)) {
            report.failed_rva = function.begin;
            return ProbeStatus::BoundaryMismatch;
        }
        ++report.code_entries;
        if (module) {
            std::array<std::byte, entry_check_bytes> loaded{};
            if (!read_loaded(module, function.begin, loaded) ||
                std::memcmp(loaded.data(), prefix.data(), prefix.size()) != 0) {
                report.failed_rva = function.begin;
                return ProbeStatus::LoadedImageMismatch;
            }
            ++report.checked_loaded_entries;
        }
    }
    for (const auto rva : globals) {
        IMAGE_SECTION_HEADER section{};
        if (!image.section(rva, sizeof(std::uint64_t), IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE, section)) {
            report.failed_rva = rva;
            return ProbeStatus::BoundaryMismatch;
        }
        ++report.renderer_globals;
    }
    return ProbeStatus::Verified;
}

} // namespace

ProbeStatus p6_rage_probe_file_v1(const wchar_t* path, ProbeReport* report) noexcept {
    if (!report) return ProbeStatus::InvalidArgument;
    *report = {};
    if (!path || !*path) return ProbeStatus::InvalidArgument;
    return probe(path, nullptr, false, *report);
}

ProbeStatus p6_rage_probe_mapped_file_v1(const wchar_t* path, ProbeReport* report) noexcept {
    if (!report) return ProbeStatus::InvalidArgument;
    *report = {};
    if (!path || !*path) return ProbeStatus::InvalidArgument;
    return probe(path, nullptr, true, *report);
}

ProbeStatus p6_rage_probe_current_process_v1(ProbeReport* report) noexcept {
    if (!report) return ProbeStatus::InvalidArgument;
    *report = {};
    const auto module = GetModuleHandleW(nullptr);
    std::array<wchar_t, 32768> path{};
    const auto length = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
    if (!module || length == 0 || length >= path.size()) return ProbeStatus::FileUnavailable;
    return probe(path.data(), module, false, *report);
}

} // namespace project6::rage_runtime

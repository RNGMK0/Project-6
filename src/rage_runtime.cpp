#include "project6/rage_runtime.hpp"
#include "project6/scarlett_rhi_adapter.hpp"

#include <windows.h>
#include <bcrypt.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstring>
#include <limits>
#include <new>
#include <span>
#include <string_view>

namespace project6::rage_runtime {

struct PassiveSession {
    const void* image_base;
    std::uint64_t identity;
};

namespace {

using scarlett_abi::ScarlettBuildConstants;
using scarlett_abi::ScarlettHookRvaTable;
using Bytes = std::span<const std::byte>;
constexpr std::uint64_t title_file_bytes = 120181760;
constexpr std::size_t entry_check_bytes = 12;

struct DrawCallSite {
    std::uint32_t call;
    std::uint32_t target;
};

constexpr std::size_t near_call_bytes = 5;
constexpr std::uint32_t nonindexed_draw_call = 0x0bff03;
constexpr std::array nonindexed_draw_instructions{
    std::byte{0xff}, std::byte{0x50}, std::byte{0x60},
};
constexpr std::uint32_t inline_draw_publish = 0x0bffb2;
constexpr std::array inline_draw_instructions{
    std::byte{0x48}, std::byte{0x89}, std::byte{0x47}, std::byte{0x18},
};
constexpr std::uint32_t graphics_root_srv_read = 0x03230e;
constexpr std::array graphics_root_srv_instructions{
    std::byte{0x48}, std::byte{0x8b}, std::byte{0x4f}, std::byte{0x18},
};

struct DrawInstruction {
    std::uint32_t rva;
    Bytes bytes;
};
constexpr DrawInstruction nonindexed_draw{nonindexed_draw_call, nonindexed_draw_instructions};
constexpr DrawInstruction inline_draw{inline_draw_publish, inline_draw_instructions};
constexpr DrawInstruction first_graphics_root_srv{graphics_root_srv_read, graphics_root_srv_instructions};
constexpr std::uint32_t renderer_device_slot = 0x75df048;
constexpr std::uint32_t renderer_queue_slot = 0x8759ff8;

struct LifecycleSite {
    std::uint32_t call;
    std::uint32_t target;
    std::uint32_t observation;
    RendererLifecyclePhase phase;
};
constexpr std::array lifecycle_sites{
    LifecycleSite{0x19f4f4f, ScarlettHookRvaTable::kDeviceInit, 0x19f4f54, RendererLifecyclePhase::DeviceReturn},
    LifecycleSite{0x5804379, ScarlettHookRvaTable::kSubsystemInit, 0x580437e, RendererLifecyclePhase::SubsystemReturn},
    LifecycleSite{0x22468c0, 0x43a4980, 0x22468c0, RendererLifecyclePhase::ShutdownEntry},
};
constexpr std::array draw_calls{
    DrawCallSite{0x248cf0c, ScarlettHookRvaTable::kDrawCtxFlush},
    DrawCallSite{0x248cf36, 0x32130},
};
constexpr std::uint32_t buffer_call = 0x4ec5491;
constexpr std::uint32_t buffer_thunk = 0x4ec54f0;
constexpr std::array<std::uint32_t, 4> buffer_retirement_calls{0x1b4da37, 0x24736e8, 0x2496d42, 0x4fafd7f};
constexpr std::uint32_t buffer_retirement_thunk = 0x4fafda0;
constexpr std::uint32_t buffer_retirement_target = 0x4fafdb0;
constexpr std::size_t buffer_metadata_start = 0x08;
constexpr std::size_t buffer_resource_offset = 0x20;
constexpr std::uint16_t buffer_stride_mask = 0x0fff;
constexpr std::uint16_t buffer_cbv_bit = 0x04;
constexpr std::uint16_t buffer_owns_backing_bit = 0x04;

constexpr std::uint32_t present_setup = 0x24824a6;
constexpr std::uint32_t present_call = 0x24824c1;
constexpr std::uint32_t present_return = 0x24824c7;
// call [rax+0x100]; mov ecx,eax
constexpr std::array present_instructions{
    std::byte{0xff}, std::byte{0x90}, std::byte{0x00}, std::byte{0x01},
    std::byte{0x00}, std::byte{0x00}, std::byte{0x89}, std::byte{0xc1},
};
constexpr auto present_setup_size = present_call - present_setup + present_instructions.size();

struct PendingPresent {
    std::uint64_t session_identity;
    std::uint64_t invocation;
    PresentObservation capture;
};

thread_local PendingPresent pending_present{};

struct PendingBuffer {
    std::uint64_t session_identity;
    std::uint64_t invocation;
    const void* object;
    std::uint64_t supplied_backing;
    BufferObservation capture;
};

struct PendingRetirement {
    std::uint64_t session_identity;
    std::uint64_t invocation;
    const void* object;
    BufferRetirement capture;
};

thread_local PendingBuffer pending_buffer{};
thread_local PendingRetirement pending_retirement{};
std::atomic<std::uint64_t> next_identity{1};

std::uint64_t issue_identity() noexcept {
    auto value = next_identity.load(std::memory_order_relaxed);
    while (value != std::numeric_limits<std::uint64_t>::max()) {
        if (next_identity.compare_exchange_weak(value, value + 1, std::memory_order_relaxed)) return value;
    }
    return 0;
}

struct FunctionRange {
    std::uint32_t begin;
    std::uint32_t end;
};

// Bounds independently checked against the pinned image's x64 exception directory.
constexpr std::array boundary{
    FunctionRange{0x0bfa70, 0x0bffc9},
    FunctionRange{ScarlettHookRvaTable::kSubsystemInit, 0x19f5297},
    FunctionRange{ScarlettHookRvaTable::kDeviceInit, 0x2479682},
    FunctionRange{ScarlettHookRvaTable::kRendererShutdown, 0x248be46},
    FunctionRange{ScarlettHookRvaTable::kGpuPagePoolInit, 0x1e6c4c7},
    FunctionRange{ScarlettHookRvaTable::kBufferCreate, 0x6de5e},
    FunctionRange{buffer_retirement_target, 0x4fafe0a},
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

constexpr std::array<std::uint32_t, 9> globals{
    ScarlettHookRvaTable::kPoolCpuBaseGlobal,
    ScarlettHookRvaTable::kPoolCpuSpanGlobal,
    ScarlettHookRvaTable::kPoolGpuBaseGlobal,
    renderer_device_slot,
    renderer_queue_slot,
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

bool read_mapped(const void* base, std::size_t offset, std::span<std::byte> out) noexcept {
    const auto address = reinterpret_cast<std::uintptr_t>(base);
    const auto remaining = std::numeric_limits<std::uintptr_t>::max() - address;
    if (offset > remaining || out.size() > remaining - offset) return false;
    SIZE_T count = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address + offset),
                             out.data(), out.size(), &count) && count == out.size();
}

ProbeStatus probe(const wchar_t* path, const void* module, bool map_image, ProbeReport& report) noexcept {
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
        module = view.image_data;
    }
    if (module) {
        std::array<std::byte, 4096> header{};
        IMAGE_NT_HEADERS64 nt{};
        std::size_t sections = 0;
        const auto header_size = image.nt.OptionalHeader.SizeOfHeaders;
        if (header_size > header.size()) return ProbeStatus::LoadedImageMismatch;
        const auto bytes = std::span(header).first(header_size);
        if (!read_mapped(module, 0, bytes) || !read_headers(bytes, nt, sections) ||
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
            if (!read_mapped(module, function.begin, loaded) ||
                std::memcmp(loaded.data(), prefix.data(), prefix.size()) != 0) {
                report.failed_rva = function.begin;
                return ProbeStatus::LoadedImageMismatch;
            }
            ++report.checked_loaded_entries;
        }
    }
    const auto check_transfer = [&](std::uint32_t from, std::uint32_t to, std::byte opcode) noexcept {
        const auto instruction = image.backed(from, near_call_bytes, IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE);
        std::int32_t displacement = 0;
        if (instruction.empty() || instruction.front() != opcode || !read(instruction, 1, displacement) ||
            static_cast<std::int64_t>(from + near_call_bytes) + displacement != to) {
            report.failed_rva = from;
            return ProbeStatus::BoundaryMismatch;
        }
        if (module) {
            std::array<std::byte, near_call_bytes> loaded{};
            if (!read_mapped(module, from, loaded) ||
                std::memcmp(loaded.data(), instruction.data(), loaded.size()) != 0) {
                report.failed_rva = from;
                return ProbeStatus::LoadedImageMismatch;
            }
        }
        return ProbeStatus::Verified;
    };
    for (const auto site : draw_calls) {
        const auto status = check_transfer(site.call, site.target, std::byte{0xe8});
        if (status != ProbeStatus::Verified) return status;
    }
    for (const auto site : lifecycle_sites) {
        const auto status = check_transfer(site.call, site.target, std::byte{0xe8});
        if (status != ProbeStatus::Verified) return status;
    }
    constexpr std::array shutdown_tail{
        DrawCallSite{0x43a498e, 0x2497fc0}, DrawCallSite{0x2497fc0, 0x2497a90},
        DrawCallSite{0x2497b0d, ScarlettHookRvaTable::kRendererShutdown},
    };
    for (const auto branch : shutdown_tail) {
        const auto status = check_transfer(branch.call, branch.target, std::byte{0xe9});
        if (status != ProbeStatus::Verified) return status;
    }
    const auto buffer_call_status = check_transfer(buffer_call, buffer_thunk, std::byte{0xe8});
    if (buffer_call_status != ProbeStatus::Verified) return buffer_call_status;
    const auto buffer_thunk_status = check_transfer(buffer_thunk, ScarlettHookRvaTable::kBufferCreate, std::byte{0xe9});
    if (buffer_thunk_status != ProbeStatus::Verified) return buffer_thunk_status;
    for (const auto call : buffer_retirement_calls) {
        const auto status = check_transfer(call, buffer_retirement_thunk, std::byte{0xe8});
        if (status != ProbeStatus::Verified) return status;
    }
    const auto retirement_thunk_status = check_transfer(buffer_retirement_thunk, buffer_retirement_target,
                                                        std::byte{0xe9});
    if (retirement_thunk_status != ProbeStatus::Verified) return retirement_thunk_status;
    const auto present = image.backed(present_setup, static_cast<std::uint32_t>(present_setup_size),
                                      IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE);
    if (present.size() != present_setup_size ||
        std::memcmp(present.data() + (present_call - present_setup), present_instructions.data(),
                    present_instructions.size()) != 0) {
        report.failed_rva = present_call;
        return ProbeStatus::BoundaryMismatch;
    }
    if (module) {
        std::array<std::byte, present_setup_size> loaded{};
        if (!read_mapped(module, present_setup, loaded) ||
            std::memcmp(loaded.data(), present.data(), present.size()) != 0) {
            report.failed_rva = present_call;
            return ProbeStatus::LoadedImageMismatch;
        }
    }
    for (const auto site : {nonindexed_draw, inline_draw, first_graphics_root_srv}) {
        const auto original = image.backed(site.rva, static_cast<std::uint32_t>(site.bytes.size()),
                                            IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE);
        if (original.size() != site.bytes.size() ||
            std::memcmp(original.data(), site.bytes.data(), original.size()) != 0) {
            report.failed_rva = site.rva;
            return ProbeStatus::BoundaryMismatch;
        }
        if (module) {
            std::array<std::byte, inline_draw_instructions.size()> storage{};
            const auto mapped = std::span(storage).first(site.bytes.size());
            if (!read_mapped(module, site.rva, mapped) ||
                std::memcmp(mapped.data(), site.bytes.data(), mapped.size()) != 0) {
                report.failed_rva = site.rva;
                return ProbeStatus::LoadedImageMismatch;
            }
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

bool matches_present_return(const PassiveSession& session, const void* return_address) noexcept {
    const auto base = reinterpret_cast<std::uintptr_t>(session.image_base);
    const auto address = reinterpret_cast<std::uintptr_t>(return_address);
    return address >= base && address - base == present_return;
}

bool matches_present_instructions(const PassiveSession& session) noexcept {
    std::array<std::byte, present_instructions.size()> loaded{};
    return read_mapped(session.image_base, present_call, loaded) && loaded == present_instructions;
}

bool matches_pending_present(const PassiveSession& session, std::uint64_t invocation) noexcept {
    return invocation != 0 && pending_present.invocation == invocation &&
           pending_present.session_identity == session.identity;
}

PresentProbeStatus read_present_entry(const void* plane_parameters, const void* present_parameters,
                                      PresentObservation& observation) noexcept {
    constexpr std::size_t color_space_offset = 0x28;
    std::array<std::byte, color_space_offset + sizeof(std::uint32_t)> plane{};
    std::array<std::byte, sizeof(std::uint32_t)> flags{};
    if (!read_mapped(plane_parameters, 0, plane) || !read_mapped(present_parameters, 0x18, flags)) {
        return PresentProbeStatus::SnapshotUnavailable;
    }

    std::uint64_t resources = 0;
    read(plane, 0, observation.frame_token);
    read(plane, 0x08, observation.resource_count);
    read(plane, 0x10, resources);
    read(plane, color_space_offset, observation.color_space);
    read(flags, 0, observation.present_flags);
    if (observation.resource_count != 1 || observation.present_flags > 1 ||
        resources == 0 || resources > std::numeric_limits<std::uintptr_t>::max()) {
        return PresentProbeStatus::InvocationShapeMismatch;
    }

    std::array<std::byte, sizeof(std::uint64_t)> resource{};
    if (!read_mapped(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(resources)), 0, resource)) {
        return PresentProbeStatus::SnapshotUnavailable;
    }
    std::uint64_t present_resource = 0;
    read(resource, 0, present_resource);
    return present_resource != 0 ? PresentProbeStatus::Accepted : PresentProbeStatus::InvocationShapeMismatch;
}

bool read_draw_context(const void* context, DrawObservation& out, std::uint64_t* command_list = nullptr) noexcept {
    // Read the two windows holding the observed fields. Never follow a guest pointer.
    constexpr std::size_t first = 0x12328;
    constexpr std::size_t last = 0x127d8;
    std::array<std::byte, last - first> bytes{};
    std::array<std::byte, 1> tracking{};
    if (!read_mapped(context, 0x1220c, tracking) || !read_mapped(context, first, bytes)) return false;
    const auto pointer_present = [&bytes](std::size_t offset) noexcept {
        std::uint64_t pointer = 0;
        return read(bytes, offset - first, pointer) && pointer != 0;
    };
    if (pointer_present(0x12328)) out.present_fields |= HasEffectGroup;
    if (pointer_present(0x12330)) out.present_fields |= HasActivePso;
    if (pointer_present(0x123b0)) out.present_fields |= HasCachedPso;
    std::uint64_t list = 0;
    if (!read(bytes, 0x127c8 - first, list)) return false;
    if (list != 0) out.present_fields |= HasOpenCommandList;
    if (command_list) *command_list = list;
    if (pointer_present(0x127d0)) out.present_fields |= HasPoolRecord;
    out.tracks_resource_states = static_cast<std::uint8_t>(tracking[0] == std::byte{1});
    return read(bytes, 0x1237d - first, out.requested_topology) &&
           read(bytes, 0x123fd - first, out.cached_topology) &&
           read(bytes, 0x12380 - first, out.requested_shading_rate) &&
           read(bytes, 0x12400 - first, out.cached_shading_rate);
}

DrawProbeStatus verify_recording_instruction(const PassiveSession& session, const void* instruction,
                                             DrawInstruction site) noexcept {
    const auto base = reinterpret_cast<std::uintptr_t>(session.image_base);
    const auto address = reinterpret_cast<std::uintptr_t>(instruction);
    if (address < base || address - base != site.rva) return DrawProbeStatus::UnrecognizedReturnAddress;

    std::array<std::byte, inline_draw_instructions.size()> storage{};
    const auto mapped = std::span(storage).first(site.bytes.size());
    if (!read_mapped(session.image_base, site.rva, mapped) ||
        std::memcmp(mapped.data(), site.bytes.data(), mapped.size()) != 0) return DrawProbeStatus::InstructionMismatch;
    return DrawProbeStatus::Observed;
}

DrawProbeStatus read_nonindexed_context(const PassiveSession& session, const void* instruction,
    const void* render_ctx, const void* command_list, DrawInstruction site, DrawObservation& context) noexcept {
    const auto status = verify_recording_instruction(session, instruction, site);
    if (status != DrawProbeStatus::Observed) return status;
    std::uint64_t original_list = 0;
    if (!read_draw_context(render_ctx, context, &original_list)) return DrawProbeStatus::ContextUnavailable;
    if (original_list != reinterpret_cast<std::uintptr_t>(command_list)) return DrawProbeStatus::CommandListMismatch;
    context.call_rva = site.rva;
    return DrawProbeStatus::Observed;
}

bool matches_call_return(const PassiveSession& session, const void* address, std::uint32_t call) noexcept {
    const auto base = reinterpret_cast<std::uintptr_t>(session.image_base);
    const auto result = reinterpret_cast<std::uintptr_t>(address);
    return result >= base && result - base == call + near_call_bytes;
}

std::uint32_t retirement_call(const PassiveSession& session, const void* return_address) noexcept {
    for (const auto call : buffer_retirement_calls) {
        if (matches_call_return(session, return_address, call)) return call;
    }
    return 0;
}

template <typename Pending>
bool matches_invocation(const Pending& pending, const PassiveSession& session, std::uint64_t invocation) noexcept {
    return invocation != 0 && pending.invocation == invocation && pending.session_identity == session.identity;
}

BufferProbeStatus read_buffer_entry(const void* object, const void* initializer, PendingBuffer& event) noexcept {
    // The selected caller constructs four initializer qwords on its stack.
    // Read them while RDX still describes that initializer.
    std::array<std::byte, 0x18> fields{};
    std::array<std::byte, 0x20> init_fields{};
    if (!read_mapped(object, buffer_metadata_start, fields) || !read_mapped(initializer, 0, init_fields)) {
        return BufferProbeStatus::SnapshotUnavailable;
    }

    std::uint64_t source = 0, copy_bytes = 0, initial_backing = 0, declared_bytes = 0;
    auto& out = event.capture;
    read(fields, 0x00, out.element_count);
    read(fields, 0x04, out.element_stride);
    read(fields, 0x06, out.usage_flags);
    read(fields, 0x08, out.entry_pool_flags);
    read(fields, 0x10, initial_backing);
    read(init_fields, 0x00, source);
    read(init_fields, 0x08, copy_bytes);
    read(init_fields, 0x10, event.supplied_backing);
    read(init_fields, 0x18, declared_bytes);
    out.element_stride &= buffer_stride_mask;

    const auto bytes = static_cast<std::uint64_t>(out.element_count) * out.element_stride;
    const auto width = (out.usage_flags & 7) != 0 ? (bytes + 15) & ~std::uint64_t{15} : bytes;
    if (source != 0 || copy_bytes != 0 || initial_backing != event.supplied_backing || declared_bytes != bytes ||
        width > std::numeric_limits<std::uint32_t>::max()) return BufferProbeStatus::InvocationShapeMismatch;

    out.call_rva = buffer_call;
    out.target_rva = ScarlettHookRvaTable::kBufferCreate;
    out.backing_bytes = static_cast<std::uint32_t>(bytes);
    out.resource_width = static_cast<std::uint32_t>(width);
    if (event.supplied_backing != 0) out.present_fields |= HasSuppliedBacking;
    out.requests_cbv = static_cast<std::uint8_t>((out.usage_flags & buffer_cbv_bit) != 0);
    return BufferProbeStatus::Accepted;
}

BufferProbeStatus read_buffer_success(const PendingBuffer& event, BufferObservation& out,
                                      BufferBinding& binding) noexcept {
    std::array<std::byte, 0x40 - buffer_metadata_start> fields{};
    if (!read_mapped(event.object, buffer_metadata_start, fields)) return BufferProbeStatus::SnapshotUnavailable;

    std::uint32_t count = 0;
    std::uint16_t stride = 0, usage = 0;
    std::uint64_t backing = 0, resource = 0, gpu_address_or_cbv = 0;
    read(fields, 0x00, count);
    read(fields, 0x04, stride);
    read(fields, 0x06, usage);
    read(fields, 0x08, out.return_pool_flags);
    read(fields, 0x10, backing);
    read(fields, 0x18, resource);
    read(fields, 0x30, gpu_address_or_cbv);
    if (count != out.element_count || (stride & buffer_stride_mask) != out.element_stride || usage != out.usage_flags ||
        backing == 0 || (event.supplied_backing != 0 && backing != event.supplied_backing)) {
        return BufferProbeStatus::InvocationShapeMismatch;
    }

    out.result = resource == 0 ? BufferResult::BackingOnly : BufferResult::ResourceBearing;
    out.present_fields |= HasBufferBacking;
    if (resource != 0) {
        out.present_fields |= HasBufferResource;
        binding = BufferBinding{backing, resource, out.requests_cbv == 0 ? gpu_address_or_cbv : 0};
    }
    // The no-placement path clears +0x20 before joining the success tail that writes +0x38.
    if (gpu_address_or_cbv != 0) out.present_fields |= out.requests_cbv != 0 ? HasBufferCbvHandle : HasBufferGpuAddress;
    out.owns_backing = static_cast<std::uint8_t>((out.return_pool_flags & buffer_owns_backing_bit) != 0);
    return BufferProbeStatus::Accepted;
}

BufferProbeStatus finish_buffer(const PassiveSession* session, const void* original_return_address,
                                const void* buffer, std::uint64_t invocation, std::uint8_t original_al,
                                BufferObservation* observation, BufferBinding* binding) noexcept {
    if (observation) *observation = {};
    if (binding) *binding = {};
    if (!observation || !session || !original_return_address || !buffer) return BufferProbeStatus::InvalidArgument;
    if (!matches_call_return(*session, original_return_address, buffer_call)) {
        return BufferProbeStatus::UnrecognizedReturnAddress;
    }
    if (!matches_invocation(pending_buffer, *session, invocation) || pending_buffer.object != buffer) {
        return BufferProbeStatus::InvocationMismatch;
    }

    const auto event = pending_buffer;
    pending_buffer = {};
    if (original_al > 1) return BufferProbeStatus::InvocationShapeMismatch;
    auto capture = event.capture;
    BufferBinding captured_binding{};
    if (original_al != 0) {
        const auto status = read_buffer_success(event, capture, captured_binding);
        if (status != BufferProbeStatus::Accepted) return status;
    }
    *observation = capture;
    if (binding) *binding = captured_binding;
    return BufferProbeStatus::Accepted;
}

BufferProbeStatus read_retirement_entry(const void* object, BufferRetirement& out) noexcept {
    constexpr std::size_t first = 0x0e;
    std::array<std::byte, buffer_resource_offset + sizeof(out.resource) - first> fields{};
    if (!read_mapped(object, first, fields)) return BufferProbeStatus::SnapshotUnavailable;
    read(fields, 0x0e - first, out.usage_flags);
    read(fields, 0x10 - first, out.pool_flags);
    read(fields, 0x18 - first, out.backing);
    read(fields, buffer_resource_offset - first, out.resource);
    if (out.resource == 0) return BufferProbeStatus::InvocationShapeMismatch;
    out.requests_cbv = static_cast<std::uint8_t>((out.usage_flags & buffer_cbv_bit) != 0);
    out.owns_backing = static_cast<std::uint8_t>((out.pool_flags & buffer_owns_backing_bit) != 0);
    return BufferProbeStatus::Accepted;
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

ProbeStatus p6_rage_open_passive_session_v1(const wchar_t* path, const void* mapped_title_base,
                                            PassiveSession** session, ProbeReport* report) noexcept {
    if (session) *session = nullptr;
    if (report) *report = {};
    if (!session || !report || !path || !*path || !mapped_title_base) return ProbeStatus::InvalidArgument;
    const auto status = probe(path, mapped_title_base, false, *report);
    if (status != ProbeStatus::Verified) return status;
    const auto identity = issue_identity();
    if (identity == 0) return ProbeStatus::SessionUnavailable;
    *session = new (std::nothrow) PassiveSession{mapped_title_base, identity};
    return *session ? ProbeStatus::Verified : ProbeStatus::SessionUnavailable;
}

void p6_rage_close_passive_session_v1(PassiveSession* session) noexcept {
    if (session && pending_present.session_identity == session->identity) pending_present = {};
    if (session && pending_buffer.session_identity == session->identity) pending_buffer = {};
    if (session && pending_retirement.session_identity == session->identity) pending_retirement = {};
    delete session;
}

DrawProbeStatus p6_rage_observe_draw_v1(const PassiveSession* session, const void* original_return_address,
                                       const void* render_ctx, std::uint64_t dirty_mask,
                                       DrawObservation* observation) noexcept {
    if (!observation) return DrawProbeStatus::InvalidArgument;
    *observation = {};
    if (!session || !original_return_address || !render_ctx) return DrawProbeStatus::InvalidArgument;
    const auto base = reinterpret_cast<std::uintptr_t>(session->image_base);
    const auto address = reinterpret_cast<std::uintptr_t>(original_return_address);
    if (address < base) return DrawProbeStatus::UnrecognizedReturnAddress;
    for (const auto site : draw_calls) {
        if (address - base != site.call + near_call_bytes) continue;
        DrawObservation captured{};
        captured.dirty_mask = dirty_mask;
        captured.call_rva = site.call;
        captured.target_rva = site.target;
        if (!read_draw_context(render_ctx, captured)) return DrawProbeStatus::ContextUnavailable;
        *observation = captured;
        return DrawProbeStatus::Observed;
    }
    return DrawProbeStatus::UnrecognizedReturnAddress;
}

DrawProbeStatus p6_rage_observe_nonindexed_draw_v1(const PassiveSession* session, const void* original_instruction,
    const void* render_ctx, const void* command_list, std::uint32_t vertex_count, std::uint32_t instance_count,
    std::uint32_t first_vertex, NonIndexedDrawObservation* observation) noexcept {
    if (!observation) return DrawProbeStatus::InvalidArgument;
    *observation = {};
    if (!session || !original_instruction || !render_ctx || !command_list) return DrawProbeStatus::InvalidArgument;
    DrawObservation context{};
    const auto status = read_nonindexed_context(*session, original_instruction, render_ctx, command_list,
                                                nonindexed_draw, context);
    if (status != DrawProbeStatus::Observed) return status;
    *observation = NonIndexedDrawObservation{context, vertex_count, instance_count, first_vertex, 0};
    return DrawProbeStatus::Observed;
}

DrawProbeStatus p6_rage_observe_inline_nonindexed_draw_v1(const PassiveSession* session, const void* original_instruction,
    const void* render_ctx, const void* command_list, const void* next_cursor,
    NonIndexedDrawObservation* observation) noexcept {
    if (!observation) return DrawProbeStatus::InvalidArgument;
    *observation = {};
    if (!session || !original_instruction || !render_ctx || !command_list || !next_cursor) {
        return DrawProbeStatus::InvalidArgument;
    }
    DrawObservation context{};
    const auto status = read_nonindexed_context(*session, original_instruction, render_ctx, command_list,
                                                inline_draw, context);
    if (status != DrawProbeStatus::Observed) return status;

    std::array<std::uint64_t, 3> cursors{};
    if (!read_mapped(command_list, 0x18, std::as_writable_bytes(std::span(cursors)))) {
        return DrawProbeStatus::PacketUnavailable;
    }
    std::array<std::uint32_t, 5> packet{};
    const auto start = cursors[0];
    const auto limit = cursors[2];
    const auto end = reinterpret_cast<std::uintptr_t>(next_cursor);
    if (start == 0 || start >= limit || end <= start || end - start != sizeof(packet)) {
        return DrawProbeStatus::PacketShapeMismatch;
    }
    if (!read_mapped(reinterpret_cast<const void*>(static_cast<std::uintptr_t>(start)), 0,
                     std::as_writable_bytes(std::span(packet)))) return DrawProbeStatus::PacketUnavailable;
    if ((packet[0] != 0x4003c300 && packet[0] != 0x4003e600) || packet[4] != 0) {
        return DrawProbeStatus::PacketShapeMismatch;
    }
    *observation = NonIndexedDrawObservation{context, packet[2], packet[1], packet[3], packet[4]};
    return DrawProbeStatus::Observed;
}

RendererProbeStatus p6_rage_observe_renderer_lifecycle_v1(const PassiveSession* session,
    const void* original_instruction, std::uint32_t original_eax, RendererLifecycleObservation* observation) noexcept {
    if (!observation) return RendererProbeStatus::InvalidArgument;
    *observation = {};
    if (!session || !original_instruction) return RendererProbeStatus::InvalidArgument;
    const auto base = reinterpret_cast<std::uintptr_t>(session->image_base);
    const auto address = reinterpret_cast<std::uintptr_t>(original_instruction);
    if (address < base) return RendererProbeStatus::UnrecognizedInstruction;

    for (const auto site : lifecycle_sites) {
        if (address - base != site.observation) continue;
        std::array<std::byte, near_call_bytes> mapped{};
        std::int32_t displacement = 0;
        if (!read_mapped(session->image_base, site.call, mapped) || mapped.front() != std::byte{0xe8} ||
            !read(mapped, 1, displacement) || static_cast<std::int64_t>(site.call + near_call_bytes) + displacement !=
                site.target) return RendererProbeStatus::InstructionMismatch;

        auto result = DeviceInitResult::NotReported;
        if (site.phase == RendererLifecyclePhase::DeviceReturn) {
            if (original_eax > 1) return RendererProbeStatus::InvalidResult;
            result = original_eax == 1 ? DeviceInitResult::Succeeded : DeviceInitResult::Failed;
        }
        std::uint64_t device = 0, queue = 0;
        if (!read_mapped(session->image_base, renderer_device_slot, std::as_writable_bytes(std::span(&device, 1))) ||
            !read_mapped(session->image_base, renderer_queue_slot, std::as_writable_bytes(std::span(&queue, 1)))) {
            return RendererProbeStatus::GlobalsUnavailable;
        }
        std::uint32_t slots = 0;
        if (device != 0) slots |= HasRendererDeviceSlot;
        if (queue != 0) slots |= HasRendererDirectQueueSlot;
        *observation = RendererLifecycleObservation{site.observation, slots, site.phase, result};
        return RendererProbeStatus::Observed;
    }
    return RendererProbeStatus::UnrecognizedInstruction;
}

DrawProbeStatus p6_rage_observe_first_graphics_root_srv_v1(const PassiveSession* session,
    const void* original_instruction, const void* render_ctx, const void* command_list, std::uint32_t base_parameter,
    std::uint32_t range_index, std::uint64_t guest_gpu_address, GraphicsRootSrvObservation* observation) noexcept {
    if (!observation) return DrawProbeStatus::InvalidArgument;
    *observation = {};
    if (!session || !original_instruction || !render_ctx || !command_list) return DrawProbeStatus::InvalidArgument;
    const auto status = verify_recording_instruction(*session, original_instruction, first_graphics_root_srv);
    if (status != DrawProbeStatus::Observed) return status;
    if (base_parameter != 0 || range_index != 0 || guest_gpu_address == 0) return DrawProbeStatus::BindingMismatch;

    std::uint64_t stored_list = 0, stored_srv = 0;
    if (!read_mapped(render_ctx, 0x127c8, std::as_writable_bytes(std::span(&stored_list, 1))) ||
        !read_mapped(render_ctx, 0x0da40, std::as_writable_bytes(std::span(&stored_srv, 1)))) {
        return DrawProbeStatus::ContextUnavailable;
    }
    if (stored_list != reinterpret_cast<std::uintptr_t>(command_list)) return DrawProbeStatus::CommandListMismatch;
    if (stored_srv != guest_gpu_address) return DrawProbeStatus::BindingMismatch;
    *observation = GraphicsRootSrvObservation{stored_srv, 0};
    return DrawProbeStatus::Observed;
}

BufferProbeStatus p6_rage_begin_buffer_v1(const PassiveSession* session, const void* original_return_address,
                                          const void* buffer, const void* initializer,
                                          std::uint64_t* invocation) noexcept {
    if (!invocation) return BufferProbeStatus::InvalidArgument;
    *invocation = 0;
    if (!session || !original_return_address || !buffer || !initializer) return BufferProbeStatus::InvalidArgument;
    if (!matches_call_return(*session, original_return_address, buffer_call)) {
        return BufferProbeStatus::UnrecognizedReturnAddress;
    }
    if (pending_buffer.invocation != 0) return BufferProbeStatus::InvocationPending;

    PendingBuffer event{};
    const auto status = read_buffer_entry(buffer, initializer, event);
    if (status != BufferProbeStatus::Accepted) return status;
    event.invocation = issue_identity();
    if (event.invocation == 0) return BufferProbeStatus::InvocationUnavailable;
    event.session_identity = session->identity;
    event.object = buffer;
    pending_buffer = event;
    *invocation = event.invocation;
    return BufferProbeStatus::Accepted;
}

BufferProbeStatus p6_rage_finish_buffer_v1(const PassiveSession* session, const void* original_return_address,
                                           const void* buffer, std::uint64_t invocation, std::uint8_t original_al,
                                           BufferObservation* observation) noexcept {
    return finish_buffer(session, original_return_address, buffer, invocation, original_al, observation, nullptr);
}

BufferProbeStatus p6_rage_finish_buffer_with_binding_v1(const PassiveSession* session,
                                                       const void* original_return_address, const void* buffer,
                                                       std::uint64_t invocation, std::uint8_t original_al,
                                                       BufferObservation* observation, BufferBinding* binding) noexcept {
    if (!binding) {
        if (observation) *observation = {};
        return BufferProbeStatus::InvalidArgument;
    }
    return finish_buffer(session, original_return_address, buffer, invocation, original_al, observation, binding);
}

BufferProbeStatus p6_rage_cancel_buffer_v1(const PassiveSession* session, std::uint64_t invocation) noexcept {
    if (!session) return BufferProbeStatus::InvalidArgument;
    if (!matches_invocation(pending_buffer, *session, invocation)) return BufferProbeStatus::InvocationMismatch;
    pending_buffer = {};
    return BufferProbeStatus::Accepted;
}

BufferProbeStatus p6_rage_begin_buffer_retirement_v1(const PassiveSession* session, const void* original_return_address,
                                                     const void* buffer, std::uint64_t* invocation) noexcept {
    if (!invocation) return BufferProbeStatus::InvalidArgument;
    *invocation = 0;
    if (!session || !original_return_address || !buffer) return BufferProbeStatus::InvalidArgument;
    const auto call = retirement_call(*session, original_return_address);
    if (call == 0) return BufferProbeStatus::UnrecognizedReturnAddress;
    if (pending_retirement.invocation != 0) return BufferProbeStatus::InvocationPending;

    PendingRetirement event{};
    const auto status = read_retirement_entry(buffer, event.capture);
    if (status != BufferProbeStatus::Accepted) return status;
    event.invocation = issue_identity();
    if (event.invocation == 0) return BufferProbeStatus::InvocationUnavailable;
    event.session_identity = session->identity;
    event.object = buffer;
    event.capture.call_rva = call;
    event.capture.target_rva = buffer_retirement_target;
    pending_retirement = event;
    *invocation = event.invocation;
    return BufferProbeStatus::Accepted;
}

BufferProbeStatus p6_rage_finish_buffer_retirement_v1(const PassiveSession* session,
                                                      const void* original_return_address, const void* buffer,
                                                      std::uint64_t invocation, BufferRetirement* retirement) noexcept {
    if (!retirement) return BufferProbeStatus::InvalidArgument;
    *retirement = {};
    if (!session || !original_return_address || !buffer) return BufferProbeStatus::InvalidArgument;
    const auto call = retirement_call(*session, original_return_address);
    if (call == 0) return BufferProbeStatus::UnrecognizedReturnAddress;
    if (!matches_invocation(pending_retirement, *session, invocation) || pending_retirement.object != buffer ||
        pending_retirement.capture.call_rva != call) return BufferProbeStatus::InvocationMismatch;

    const auto capture = pending_retirement.capture;
    pending_retirement = {};
    std::uint64_t remaining_resource = 0;
    if (!read_mapped(buffer, buffer_resource_offset, std::as_writable_bytes(std::span(&remaining_resource, 1)))) {
        return BufferProbeStatus::SnapshotUnavailable;
    }
    if (remaining_resource != 0) return BufferProbeStatus::InvocationShapeMismatch;
    *retirement = capture;
    return BufferProbeStatus::Accepted;
}

BufferProbeStatus p6_rage_cancel_buffer_retirement_v1(const PassiveSession* session, std::uint64_t invocation) noexcept {
    if (!session) return BufferProbeStatus::InvalidArgument;
    if (!matches_invocation(pending_retirement, *session, invocation)) return BufferProbeStatus::InvocationMismatch;
    pending_retirement = {};
    return BufferProbeStatus::Accepted;
}

PresentProbeStatus p6_rage_begin_present_v1(const PassiveSession* session, const void* original_return_address,
                                            const void* queue, std::uint32_t plane_count,
                                            const void* plane_parameters, const void* present_parameters,
                                            std::uint64_t* invocation) noexcept {
    if (!invocation) return PresentProbeStatus::InvalidArgument;
    *invocation = 0;
    if (!session || !original_return_address || !queue) return PresentProbeStatus::InvalidArgument;
    if (!matches_present_return(*session, original_return_address)) return PresentProbeStatus::UnrecognizedReturnAddress;
    if (pending_present.invocation != 0) return PresentProbeStatus::InvocationPending;
    if (plane_count != 1) return PresentProbeStatus::InvocationShapeMismatch;
    if (!plane_parameters || !present_parameters) return PresentProbeStatus::InvalidArgument;
    if (!matches_present_instructions(*session)) return PresentProbeStatus::SiteUnavailable;

    PendingPresent event{};
    const auto status = read_present_entry(plane_parameters, present_parameters, event.capture);
    if (status != PresentProbeStatus::Accepted) return status;
    event.invocation = issue_identity();
    if (event.invocation == 0) return PresentProbeStatus::InvocationUnavailable;
    event.session_identity = session->identity;
    event.capture.call_rva = present_call;
    event.capture.plane_count = plane_count;
    pending_present = event;
    *invocation = event.invocation;
    return PresentProbeStatus::Accepted;
}

PresentProbeStatus p6_rage_finish_present_v1(const PassiveSession* session, const void* original_return_address,
                                             std::uint64_t invocation, std::int32_t original_hresult,
                                             PresentObservation* observation) noexcept {
    if (!observation) return PresentProbeStatus::InvalidArgument;
    *observation = {};
    if (!session || !original_return_address) return PresentProbeStatus::InvalidArgument;
    if (!matches_present_return(*session, original_return_address)) return PresentProbeStatus::UnrecognizedReturnAddress;
    if (!matches_pending_present(*session, invocation)) return PresentProbeStatus::InvocationMismatch;

    auto capture = pending_present.capture;
    pending_present = {};
    if (!matches_present_instructions(*session)) return PresentProbeStatus::SiteUnavailable;
    capture.original_hresult = original_hresult;
    *observation = capture;
    return PresentProbeStatus::Accepted;
}

PresentProbeStatus p6_rage_cancel_present_v1(const PassiveSession* session, std::uint64_t invocation) noexcept {
    if (!session) return PresentProbeStatus::InvalidArgument;
    if (!matches_pending_present(*session, invocation)) return PresentProbeStatus::InvocationMismatch;
    pending_present = {};
    return PresentProbeStatus::Accepted;
}

} // namespace project6::rage_runtime

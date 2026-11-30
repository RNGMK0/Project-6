#include "project6/pe_imports.hpp"

#include <array>
#include <iostream>
#include <stdexcept>
#include <string_view>

namespace {

using project6::inspection::inventory_pe_imports;

constexpr std::size_t pe = 0x80;
constexpr std::size_t optional = pe + 24;
constexpr std::size_t raw_offset = 0x200;
constexpr std::uint32_t section_rva = 0x1000;
constexpr std::uint32_t legacy_image_base = 0x400000;
using Fixture = std::array<std::byte, 0x800>;

std::size_t raw(std::uint32_t rva) {
    return raw_offset + rva - section_rva;
}

void put(Fixture& bytes, std::size_t offset, std::uint64_t value, std::size_t size) {
    for (std::size_t i = 0; i < size; ++i) {
        bytes.at(offset + i) = static_cast<std::byte>((value >> (i * 8)) & 0xff);
    }
}

void put_name(Fixture& bytes, std::uint32_t rva, std::string_view name) {
    auto offset = raw(rva);
    for (const auto c : name) {
        bytes.at(offset++) = static_cast<std::byte>(c);
    }
    bytes.at(offset) = std::byte{0};
}

std::size_t directory(bool wide, std::size_t index) {
    return optional + (wide ? 112 : 96) + index * 8;
}

Fixture make_fixture(bool wide) {
    Fixture bytes{};
    const std::size_t optional_size = wide ? 240 : 224;
    const std::size_t stride = wide ? 8 : 4;
    const auto section_header = optional + optional_size;
    const auto regular = directory(wide, 1);
    const auto delay = directory(wide, 13);

    put(bytes, 0, 0x5a4d, 2);
    put(bytes, 0x3c, pe, 4);
    put(bytes, pe, 0x00004550, 4);
    put(bytes, pe + 4, wide ? 0x8664 : 0x014c, 2);
    put(bytes, pe + 6, 1, 2);
    put(bytes, pe + 8, 0x12345678, 4);
    put(bytes, pe + 20, optional_size, 2);
    put(bytes, optional, wide ? 0x20b : 0x10b, 2);
    put(bytes, optional + (wide ? 24 : 28), wide ? 0x140000000 : legacy_image_base, wide ? 8 : 4);
    put(bytes, optional + 56, 0x2000, 4);
    put(bytes, optional + 60, raw_offset, 4);
    put(bytes, directory(wide, 0) - 4, 16, 4);
    put(bytes, section_header + 8, bytes.size() - raw_offset, 4);
    put(bytes, section_header + 12, section_rva, 4);
    put(bytes, section_header + 16, bytes.size() - raw_offset, 4);
    put(bytes, section_header + 20, raw_offset, 4);

    put(bytes, regular, 0x1000, 4);
    put(bytes, regular + 4, 40, 4);
    put(bytes, raw(0x1000), wide ? 0x1080 : 0, 4);
    put(bytes, raw(0x100c), 0x1100, 4);
    put(bytes, raw(0x1010), 0x10a0, 4);
    const auto lookup = raw(wide ? 0x1080 : 0x10a0);
    put(bytes, lookup, 0x1120, stride);
    put(bytes, lookup + stride, (std::uint64_t{1} << (stride * 8 - 1)) | 7, stride);
    put_name(bytes, 0x1100, "D3D12.dll");
    put(bytes, raw(0x1120), 42, 2);
    put_name(bytes, 0x1122, "D3D12CreateDevice");

    // PE32 uses the older delay descriptor with absolute image addresses.
    const auto delay_base = wide ? 0 : legacy_image_base;
    put(bytes, delay, 0x1200, 4);
    put(bytes, delay + 4, 64, 4);
    put(bytes, raw(0x1200), wide ? 1 : 0, 4);
    put(bytes, raw(0x1204), delay_base + 0x1300, 4);
    put(bytes, raw(0x120c), delay_base + 0x12a0, 4);
    put(bytes, raw(0x1210), delay_base + 0x1280, 4);
    put(bytes, raw(0x1280), delay_base + 0x1320, stride);
    put_name(bytes, 0x1300, "dxgi.dll");
    put_name(bytes, 0x1322, "CreateDXGIFactory2");
    return bytes;
}

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void verify_inventory(bool wide) {
    const auto inventory = inventory_pe_imports(make_fixture(wide));
    require(inventory.pe32_plus == wide && inventory.machine == (wide ? 0x8664 : 0x014c) &&
                inventory.timestamp == 0x12345678 && inventory.image_size == 0x2000,
            "Image metadata changed");
    require(inventory.imports.size() == 3, "Wrong import count");
    const auto& named = inventory.imports[0];
    require(named.module == "D3D12.dll" && named.name == "D3D12CreateDevice" && !named.ordinal &&
                named.lookup_slot_rva == (wide ? 0x1080u : 0x10a0u) && named.address_slot_rva == 0x10a0 &&
                !named.delay_loaded,
            "Regular import or IAT fallback decoded incorrectly");
    const auto& ordinal = inventory.imports[1];
    require(ordinal.module == named.module && ordinal.name.empty() && ordinal.ordinal == 7 &&
                ordinal.lookup_slot_rva == named.lookup_slot_rva + (wide ? 8 : 4) &&
                ordinal.address_slot_rva == named.address_slot_rva + (wide ? 8 : 4) && !ordinal.delay_loaded,
            "Ordinal flag or thunk stride decoded incorrectly");
    const auto& delayed = inventory.imports[2];
    require(delayed.module == "dxgi.dll" && delayed.name == "CreateDXGIFactory2" && !delayed.ordinal &&
                delayed.lookup_slot_rva == 0x1280 && delayed.address_slot_rva == 0x12a0 && delayed.delay_loaded,
            "Delay import decoded incorrectly");

    auto no_imports = make_fixture(wide);
    put(no_imports, directory(wide, 1), 0, 8);
    put(no_imports, directory(wide, 13), 0, 8);
    require(inventory_pe_imports(no_imports).imports.empty(), "Absent import directories were rejected");
}

void verify_provider_census() {
    using namespace project6::inspection;
    auto provider_image = make_fixture(true);
    put(provider_image, directory(true, 0), 0x1400, 4);
    put(provider_image, directory(true, 0) + 4, 40, 4);
    put(provider_image, raw(0x1410), 6, 4);
    put(provider_image, raw(0x1414), 3, 4);
    put(provider_image, raw(0x1418), 1, 4);
    put(provider_image, raw(0x141c), 0x1440, 4);
    put(provider_image, raw(0x1420), 0x1450, 4);
    put(provider_image, raw(0x1424), 0x1458, 4);
    put(provider_image, raw(0x1440), 0x1500, 4);
    put(provider_image, raw(0x1444), 0x1510, 4);
    put(provider_image, raw(0x1450), 0x1460, 4);
    put_name(provider_image, 0x1460, "D3D12CreateDevice");
    const auto exports = inventory_pe_exports(provider_image);
    const auto imports = inventory_pe_imports(make_fixture(true));
    require(classify_pe_import(imports.imports[0], &exports, false) == ImportAvailability::ExportUnverified,
            "A regular export-name match alone was marked verified");
    require(classify_pe_import(imports.imports[0], &exports, true) == ImportAvailability::Verified,
            "Verified binding did not require and match a provider export");
    require(classify_pe_import(imports.imports[1], &exports, false) == ImportAvailability::ExportUnverified,
            "A populated ordinal or its table base was lost");
    auto hole = imports.imports[1];
    hole.ordinal = std::uint16_t{8};
    require(classify_pe_import(hole, &exports, true) == ImportAvailability::Missing,
            "A zero export-table entry resolved as an ordinal");
    require(imports.imports[2].delay_loaded &&
                classify_pe_import(imports.imports[2], nullptr, false) == ImportAvailability::Missing,
            "A delay import with no provider did not report missing");

    put(provider_image, raw(0x1458), 3, 2);
    try {
        (void)inventory_pe_exports(provider_image);
    } catch (const std::runtime_error&) {
        return;
    }
    throw std::runtime_error("Accepted a name index past the export address table");
}

void expect_error(std::span<const std::byte> bytes, std::string_view expected) {
    try {
        (void)inventory_pe_imports(bytes);
    } catch (const std::runtime_error& error) {
        require(error.what() == expected, error.what());
        return;
    }
    throw std::runtime_error("Malformed PE image accepted");
}

void verify_malformed_images() {
    const auto original = make_fixture(true);
    expect_error(std::span<const std::byte>(original).first(0x100), "Truncated PE optional header");
    auto bytes = original;
    put(bytes, 0x3c, 0xffffffff, 4);
    expect_error(bytes, "Invalid PE header offset");

    bytes = original;
    put(bytes, directory(true, 0) - 4, 17, 4);
    expect_error(bytes, "PE data directories exceed the optional header");

    bytes = original;
    put(bytes, optional + 240 + 16, 0x601, 4);
    expect_error(bytes, "PE section exceeds file size");

    bytes = original;
    put(bytes, directory(true, 1) + 4, 20, 4);
    expect_error(bytes, "Unterminated PE import directory");

    bytes = original;
    put(bytes, raw(0x1080), 0x1600, 8);
    expect_error(bytes, "Import RVA has no backing file bytes");

    bytes = original;
    put(bytes, raw(0x1000), 0x15f8, 4);
    put(bytes, raw(0x15f8), 0x8000000000000007, 8);
    expect_error(bytes, "Unterminated PE import lookup table");

    bytes = original;
    put(bytes, raw(0x1088), 0x8000000000010007, 8);
    expect_error(bytes, "Invalid PE ordinal import");

    bytes = original;
    put(bytes, raw(0x100c), 0x15ff, 4);
    put(bytes, raw(0x15ff), 'D', 1);
    expect_error(bytes, "Unterminated or oversized PE import name");

    bytes = original;
    put(bytes, raw(0x1010), 0x1ff8, 4);
    expect_error(bytes, "PE import address slot exceeds the image");

    bytes = original;
    put(bytes, raw(0x1200), 2, 4);
    expect_error(bytes, "Unknown PE delay import attributes");

    bytes = make_fixture(false);
    put(bytes, raw(0x1004), 1, 4);
    expect_error(bytes, "Bound PE imports have no lookup table");
}

} // namespace

int main() {
    try {
        verify_inventory(true);
        verify_inventory(false);
        verify_provider_census();
        verify_malformed_images();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

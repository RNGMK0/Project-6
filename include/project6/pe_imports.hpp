#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace project6::inspection {

struct PeImport {
    std::string module;
    std::string name;
    std::optional<std::uint16_t> ordinal;
    std::uint32_t lookup_slot_rva;
    std::uint32_t address_slot_rva;
    bool delay_loaded;
};

struct PeImportInventory {
    std::uint16_t machine;
    std::uint32_t timestamp;
    std::uint32_t image_size;
    bool pe32_plus;
    std::vector<PeImport> imports;
};

// Reads PE file bytes and reports imports in table order. Malformed images throw
// std::runtime_error. The RVAs identify import slots, not code or host addresses.
PeImportInventory inventory_pe_imports(std::span<const std::byte> file);

struct PeExportInventory {
    std::uint16_t machine;
    std::vector<std::uint32_t> ordinals;
    std::vector<std::string> names;

    [[nodiscard]] bool contains(const PeImport& symbol) const;
};

// Includes named and ordinal-only exports. A forwarding entry is export
// evidence. The caller still needs a verified ABI to bind it.
PeExportInventory inventory_pe_exports(std::span<const std::byte> file);

enum class ImportAvailability { Missing, ExportUnverified, Verified };

[[nodiscard]] ImportAvailability classify_pe_import(
    const PeImport& symbol, const PeExportInventory* provider, bool verified_binding);

} // namespace project6::inspection

#include "project6/pe_imports.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace project6::inspection {
namespace {

using Bytes = std::span<const std::byte>;

[[noreturn]] void invalid(const char* reason) {
    throw std::runtime_error(reason);
}

Bytes slice(Bytes bytes, std::size_t offset, std::size_t size, const char* reason) {
    if (offset > bytes.size() || size > bytes.size() - offset) {
        invalid(reason);
    }
    return bytes.subspan(offset, size);
}

template <typename UInt>
UInt read_le(Bytes bytes, std::size_t offset) {
    const auto field = slice(bytes, offset, sizeof(UInt), "Truncated PE field");
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < sizeof(UInt); ++i) {
        value |= std::to_integer<std::uint64_t>(field[i]) << (8 * i);
    }
    return static_cast<UInt>(value);
}

struct Section {
    std::uint32_t rva;
    Bytes raw;
};

class Image {
public:
    explicit Image(Bytes file) : file_(file) {
        if (read_le<std::uint16_t>(file, 0) != 0x5a4d) {
            invalid("Missing PE DOS signature");
        }
        const auto pe_offset = read_le<std::uint32_t>(file, 0x3c);
        if (pe_offset > file.size()) {
            invalid("Invalid PE header offset");
        }
        const auto headers = file.subspan(pe_offset);
        if (read_le<std::uint32_t>(headers, 0) != 0x00004550) {
            invalid("Missing PE signature");
        }
        constexpr std::size_t optional_offset = 24;
        const auto section_count = read_le<std::uint16_t>(headers, 6);
        const auto optional_size = read_le<std::uint16_t>(headers, 20);
        const auto optional = slice(headers, optional_offset, optional_size, "Truncated PE optional header");
        const auto magic = read_le<std::uint16_t>(optional, 0);
        if (magic != 0x10b && magic != 0x20b) {
            invalid("Unsupported PE optional header format");
        }

        inventory_.machine = read_le<std::uint16_t>(headers, 4);
        inventory_.timestamp = read_le<std::uint32_t>(headers, 8);
        inventory_.image_size = read_le<std::uint32_t>(optional, 56);
        inventory_.pe32_plus = magic == 0x20b;
        image_base_ = inventory_.pe32_plus ? read_le<std::uint64_t>(optional, 24)
                                          : read_le<std::uint32_t>(optional, 28);
        headers_size_ = read_le<std::uint32_t>(optional, 60);

        const std::size_t directory_offset = inventory_.pe32_plus ? 112 : 96;
        const auto directory_count = read_le<std::uint32_t>(optional, directory_offset - 4);
        if (directory_count > (optional.size() - directory_offset) / 8) {
            invalid("PE data directories exceed the optional header");
        }
        directories_ = optional.subspan(directory_offset, static_cast<std::size_t>(directory_count) * 8);

        constexpr std::size_t section_entry_size = 40;
        const auto section_offset = optional_offset + optional_size;
        const auto section_size = section_entry_size * section_count;
        const auto section_table = slice(headers, section_offset, section_size, "Truncated PE section table");
        if (section_count > 96 || headers_size_ > file.size() || headers_size_ > inventory_.image_size ||
            headers_size_ < static_cast<std::uint64_t>(pe_offset) + section_offset + section_size) {
            invalid("Invalid PE image or header size");
        }

        for (std::size_t offset = 0; offset < section_table.size(); offset += section_entry_size) {
            const auto rva = read_le<std::uint32_t>(section_table, offset + 12);
            const auto raw_size = read_le<std::uint32_t>(section_table, offset + 16);
            const auto raw_offset = read_le<std::uint32_t>(section_table, offset + 20);
            if (raw_size == 0) {
                continue;
            }
            if (rva < headers_size_ || rva >= inventory_.image_size || raw_offset < headers_size_) {
                invalid("Invalid PE section bounds");
            }
            const auto raw = slice(file, raw_offset, raw_size, "PE section exceeds file size");
            sections_.push_back({rva, raw.first(std::min(raw_size, inventory_.image_size - rva))});
        }
        std::ranges::sort(sections_, {}, &Section::rva);
        for (std::size_t i = 1; i < sections_.size(); ++i) {
            const auto& previous = sections_[i - 1];
            if (sections_[i].rva - previous.rva < previous.raw.size()) {
                invalid("Overlapping PE sections");
            }
        }
    }

    PeImportInventory inventory() {
        read_directory(1, false);
        read_directory(13, true);
        return std::move(inventory_);
    }

    PeExportInventory exports() const {
        PeExportInventory result{inventory_.machine, {}, {}};
        if (directories_.empty()) return result;
        const auto rva = read_le<std::uint32_t>(directories_, 0);
        const auto size = read_le<std::uint32_t>(directories_, 4);
        if (rva == 0 && size == 0) return result;
        if (rva == 0 || size < 40 || static_cast<std::uint64_t>(rva) + size > inventory_.image_size) {
            invalid("Invalid PE export directory");
        }
        const auto directory = slice(at_rva(rva), 0, 40, "Truncated PE export directory");
        const auto base = read_le<std::uint32_t>(directory, 16);
        const auto address_count = read_le<std::uint32_t>(directory, 20);
        const auto name_count = read_le<std::uint32_t>(directory, 24);
        const auto table = [&](std::size_t field, std::uint32_t count, std::size_t stride) {
            if (count == 0) return Bytes{};
            const auto address = read_le<std::uint32_t>(directory, field);
            if (address == 0) invalid("Missing PE export table");
            const auto bytes = at_rva(address);
            if (count > bytes.size() / stride) invalid("Truncated PE export table");
            return bytes.first(count * stride);
        };
        const auto addresses = table(28, address_count, 4);
        const auto names = table(32, name_count, 4);
        const auto indices = table(36, name_count, 2);
        for (std::size_t index = 0; index < address_count; ++index) {
            const auto address = read_le<std::uint32_t>(addresses, index * 4);
            if (address == 0) continue;
            const auto ordinal = static_cast<std::uint64_t>(base) + index;
            if (ordinal > UINT32_MAX || address >= inventory_.image_size) invalid("Invalid PE export address");
            result.ordinals.push_back(static_cast<std::uint32_t>(ordinal));
        }
        for (std::size_t index = 0; index < name_count; ++index) {
            const auto target = read_le<std::uint16_t>(indices, index * 2);
            if (target >= address_count || read_le<std::uint32_t>(addresses, static_cast<std::size_t>(target) * 4) == 0) {
                invalid("Invalid PE named export index");
            }
            const auto name = read_le<std::uint32_t>(names, index * 4);
            if (name == 0) invalid("Missing PE export name");
            result.names.push_back(read_name(name, 0));
        }
        return result;
    }

private:
    Bytes at_rva(std::uint32_t rva) const {
        if (rva < headers_size_) {
            return file_.subspan(rva, headers_size_ - rva);
        }
        for (const auto& section : sections_) {
            if (rva < section.rva) {
                break;
            }
            const auto offset = rva - section.rva;
            if (offset < section.raw.size()) {
                return section.raw.subspan(offset);
            }
        }
        invalid("Import RVA has no backing file bytes");
    }

    std::uint32_t import_rva(std::uint64_t value, bool rva_based) const {
        if (!rva_based) {
            if (value < image_base_) {
                invalid("Delay import VA is below the image base");
            }
            value -= image_base_;
        }
        if (value == 0 || value >= inventory_.image_size) {
            invalid("PE import RVA is outside the image");
        }
        return static_cast<std::uint32_t>(value);
    }

    std::string read_name(std::uint32_t rva, std::size_t skip) const {
        const auto data = at_rva(rva);
        std::string name;
        constexpr std::size_t max_name_length = 4096;
        for (std::size_t i = skip; i < data.size() && name.size() <= max_name_length; ++i) {
            const auto c = std::to_integer<unsigned char>(data[i]);
            if (c == 0 && !name.empty()) {
                return name;
            }
            if (c < 0x20 || c > 0x7e) {
                invalid("Invalid character in PE import name");
            }
            name += static_cast<char>(c);
        }
        invalid("Unterminated or oversized PE import name");
    }

    void read_thunks(const std::string& module, std::uint32_t lookup, std::uint32_t address,
                     bool delay_loaded, bool rva_based) {
        const auto data = at_rva(lookup);
        const std::size_t stride = inventory_.pe32_plus ? 8 : 4;
        const std::uint64_t ordinal_flag = std::uint64_t{1} << (stride * 8 - 1);
        constexpr std::size_t max_imports = 1'000'000;

        for (std::size_t offset = 0; offset < data.size() / stride * stride; offset += stride) {
            const auto value = inventory_.pe32_plus ? read_le<std::uint64_t>(data, offset)
                                                    : read_le<std::uint32_t>(data, offset);
            if (value == 0) {
                return;
            }
            if (inventory_.imports.size() == max_imports) {
                invalid("PE image has too many imports");
            }

            const auto address_slot = static_cast<std::uint64_t>(address) + offset;
            if (address_slot + stride > inventory_.image_size) {
                invalid("PE import address slot exceeds the image");
            }
            PeImport entry{module, {}, {}, lookup + static_cast<std::uint32_t>(offset),
                           static_cast<std::uint32_t>(address_slot), delay_loaded};
            if ((value & ordinal_flag) != 0) {
                if ((value & ~(ordinal_flag | 0xffff)) != 0) {
                    invalid("Invalid PE ordinal import");
                }
                entry.ordinal = static_cast<std::uint16_t>(value & 0xffff);
            } else {
                entry.name = read_name(import_rva(value, rva_based), 2); // Skip the hint.
            }
            inventory_.imports.push_back(std::move(entry));
        }
        invalid("Unterminated PE import lookup table");
    }

    void read_directory(std::size_t index, bool delay_loaded) {
        const std::size_t directory_offset = index * 8;
        if (directory_offset >= directories_.size()) {
            return;
        }
        const auto rva = read_le<std::uint32_t>(directories_, directory_offset);
        const auto size = read_le<std::uint32_t>(directories_, directory_offset + 4);
        if (rva == 0 && size == 0) {
            return;
        }
        if (rva == 0 || size == 0) {
            invalid("Incomplete PE import directory bounds");
        }

        const auto data = slice(at_rva(rva), 0, size, "Truncated PE import directory");
        const std::size_t stride = delay_loaded ? 32 : 20;
        for (std::size_t offset = 0; offset < data.size() / stride * stride; offset += stride) {
            const auto descriptor = data.subspan(offset, stride);
            if (std::ranges::all_of(descriptor, [](std::byte value) { return value == std::byte{0}; })) {
                return;
            }

            if (delay_loaded) {
                const auto attributes = read_le<std::uint32_t>(descriptor, 0);
                if (attributes > 1) {
                    invalid("Unknown PE delay import attributes");
                }
                const bool rva_based = attributes == 1;
                const auto name = import_rva(read_le<std::uint32_t>(descriptor, 4), rva_based);
                const auto address = import_rva(read_le<std::uint32_t>(descriptor, 12), rva_based);
                const auto lookup = import_rva(read_le<std::uint32_t>(descriptor, 16), rva_based);
                read_thunks(read_name(name, 0), lookup, address, true, rva_based);
            } else {
                const auto lookup = read_le<std::uint32_t>(descriptor, 0);
                const auto timestamp = read_le<std::uint32_t>(descriptor, 4);
                const auto name = import_rva(read_le<std::uint32_t>(descriptor, 12), true);
                const auto address = import_rva(read_le<std::uint32_t>(descriptor, 16), true);
                if (lookup == 0 && timestamp != 0) {
                    invalid("Bound PE imports have no lookup table");
                }
                read_thunks(read_name(name, 0), lookup == 0 ? address : import_rva(lookup, true), address,
                            false, true);
            }
        }
        invalid("Unterminated PE import directory");
    }

    Bytes file_;
    Bytes directories_;
    PeImportInventory inventory_{};
    std::uint64_t image_base_ = 0;
    std::uint32_t headers_size_ = 0;
    std::vector<Section> sections_;
};

} // namespace

PeImportInventory inventory_pe_imports(std::span<const std::byte> file) {
    return Image(file).inventory();
}

PeExportInventory inventory_pe_exports(std::span<const std::byte> file) {
    return Image(file).exports();
}

bool PeExportInventory::contains(const PeImport& symbol) const {
    if (symbol.ordinal) return std::ranges::binary_search(ordinals, static_cast<std::uint32_t>(*symbol.ordinal));
    return std::ranges::find(names, symbol.name) != names.end();
}

ImportAvailability classify_pe_import(const PeImport& symbol, const PeExportInventory* provider,
                                      bool verified_binding) {
    if (!provider || !provider->contains(symbol)) return ImportAvailability::Missing;
    return verified_binding ? ImportAvailability::Verified : ImportAvailability::ExportUnverified;
}

} // namespace project6::inspection

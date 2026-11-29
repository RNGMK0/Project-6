#include "project6/linear_texture.hpp"

#include <algorithm>
#include <array>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {

using project6::rhi::LinearRgba8View;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <class Exception, class Operation>
void rejects(Operation operation, const char* message) {
    try {
        operation();
    } catch (const Exception&) {
        return;
    }
    throw std::runtime_error(message);
}

void verify_rows() {
    constexpr std::byte padding{0xff};
    constexpr std::array<std::byte, 23> source{
        padding, padding, padding,
        std::byte{1}, std::byte{2}, std::byte{3}, std::byte{4},
        std::byte{5}, std::byte{6}, std::byte{7}, std::byte{8},
        padding, padding, padding, padding,
        std::byte{9}, std::byte{10}, std::byte{11}, std::byte{12},
        std::byte{13}, std::byte{14}, std::byte{15}, std::byte{16},
    };
    const LinearRgba8View view(source, 2, 2, 3, 12);
    require(view.width() == 2 && view.height() == 2 && view.row_bytes() == 8,
            "View has incorrect dimensions or pixel row size");
    const auto first = std::span(source).subspan(3, 8);
    const auto second = std::span(source).subspan(15, 8);
    require(std::ranges::equal(view.row(0), first) && view.row(0).data() == first.data(),
            "First row included source padding or used the wrong offset");
    require(std::ranges::equal(view.row(1), second) && view.row(1).data() == second.data(),
            "Exact final row placement failed");
    rejects<std::out_of_range>([&] { (void)view.row(2); }, "One-past-last row was accepted");

    const LinearRgba8View tight{std::span(source).subspan(3, 8), 1, 2, 0, 4};
    require(tight.row(1).data() == source.data() + 7, "Tightly packed rows used the wrong pitch");
    const LinearRgba8View one_row(source, 2, 1, 15, std::numeric_limits<std::size_t>::max());
    require(std::ranges::equal(one_row.row(0), second), "A single row required trailing padding");
}

void verify_invalid_layouts() {
    const std::array<std::byte, 23> source{};
    constexpr auto size_max = std::numeric_limits<std::size_t>::max();
    constexpr auto dimension_max = std::numeric_limits<std::uint32_t>::max();
    rejects<std::invalid_argument>([&] { LinearRgba8View view(source, 0, 1, 0, 4); },
                                   "Accepted zero width");
    rejects<std::invalid_argument>([&] { LinearRgba8View view(source, 1, 0, 0, 4); },
                                   "Accepted zero height");
    rejects<std::invalid_argument>([&] { LinearRgba8View view(source, 2, 2, 0, 7); },
                                   "Accepted a pitch smaller than a pixel row");
    rejects<std::invalid_argument>([&] { LinearRgba8View view(source, 1, 2, 0, 0); },
                                   "Accepted zero pitch");
    rejects<std::out_of_range>([&] { LinearRgba8View view({}, 1, 1, 0, 4); },
                              "Accepted an empty source");
    rejects<std::out_of_range>([&] { LinearRgba8View view(source, 1, 1, 20, 4); },
                              "Accepted a truncated first row");
    rejects<std::out_of_range>([&] { LinearRgba8View view(source, 2, 2, 4, 12); },
                              "Accepted a truncated final row");
    rejects<std::out_of_range>([&] { LinearRgba8View view(source, 1, 1, size_max, 4); },
                              "Accepted an overflowing row offset");
    rejects<std::out_of_range>([&] { LinearRgba8View view(source, 1, 3, 0, size_max / 2 + 1); },
                              "Wrapped final-row pitch multiplication");
    if constexpr (size_max < static_cast<std::uint64_t>(dimension_max) * 4) {
        rejects<std::length_error>([&] { LinearRgba8View view(source, dimension_max, 1, 0, size_max); },
                                   "Wrapped width-to-byte multiplication");
    } else {
        rejects<std::out_of_range>([&] { LinearRgba8View view(source, dimension_max, 1, 0, size_max); },
                                  "Accepted a pixel row larger than the source");
    }
}

} // namespace

int main() {
    try {
        verify_rows();
        verify_invalid_layouts();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

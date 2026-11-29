#include "project6/descriptor_writes.hpp"

#include <array>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace {

using project6::rhi::DescriptorRange;
using project6::rhi::DescriptorWrites;
using project6::rhi::find_unreported_descriptor_writes;

void verify() {
    constexpr std::uint32_t capacity = 257;
    DescriptorWrites writes(capacity);
    writes.notify({256, 1});
    writes.notify({64, 64});
    writes.notify({62, 4});
    writes.notify({128, 1});
    writes.notify({90, 1});

    const auto reported = writes.take();
    if (reported != std::vector<DescriptorRange>{{62, 67}, {256, 1}} || !writes.take().empty()) {
        throw std::runtime_error("Descriptor notifications did not merge and drain");
    }
    writes.notify({0, 1});
    try {
        writes.notify({256, std::numeric_limits<std::uint32_t>::max()});
        throw std::runtime_error("Accepted an overflowing descriptor notification");
    } catch (const std::out_of_range&) {
        if (writes.take() != std::vector<DescriptorRange>{{0, 1}}) {
            throw std::runtime_error("An invalid notification changed the pending ranges");
        }
    }

    constexpr std::size_t stride = 32;
    const std::array<std::byte, capacity * stride> before{};
    auto after = before;
    for (const std::uint32_t slot : {7, 8, 62, 64, 128, 129, 256}) {
        after[slot * stride + stride - 1] = std::byte{0x5a};
    }
    const auto missing = find_unreported_descriptor_writes(before, after, stride, reported);
    if (missing != std::vector<DescriptorRange>{{7, 2}, {129, 1}}) {
        throw std::runtime_error("Snapshot validation missed an unreported descriptor write");
    }
    if (!find_unreported_descriptor_writes(after, after, stride, reported).empty()) {
        throw std::runtime_error("Unchanged descriptors were reported as writes");
    }
}

} // namespace

int main() {
    try {
        verify();
        std::cout << "Verified descriptor notifications and unreported write detection\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

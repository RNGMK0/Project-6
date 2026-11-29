#include "project6/constant_ring.hpp"

#include <iostream>
#include <limits>
#include <stdexcept>

namespace {

using project6::rhi::ConstantAllocation;
using project6::rhi::ConstantRing;

void require(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <typename Exception, typename Operation>
void expect_error(Operation operation, const char* message) {
    try {
        operation();
    } catch (const Exception&) {
        return;
    }
    throw std::runtime_error(message);
}

void allocate(ConstantRing& ring, std::size_t bytes, std::uint64_t fence, ConstantAllocation expected) {
    require(ring.reserve(bytes, fence) == expected, "Unexpected constant allocation range");
    ring.commit();
}

void verify_wrap_and_retirement() {
    ConstantRing ring(1024);
    allocate(ring, 1, 2, {0, 256});
    allocate(ring, 257, 3, {256, 512});
    ring.retire(2);
    require(ring.oldest_fence() == 3, "Retirement freed a range awaiting a later fence");
    require(!ring.reserve(257, 4), "Allocation crossed the end or overwrote a live range");
    allocate(ring, 256, 4, {768, 256});
    allocate(ring, 255, 4, {0, 256});
    require(!ring.reserve(1, 4), "A full ring accepted an additional allocation");

    ring.retire(3);
    allocate(ring, 511, 5, {256, 512});
    ring.retire(4);
    require(ring.oldest_fence() == 5, "Ranges sharing a fence did not retire together");
    expect_error<std::invalid_argument>([&] { ring.retire(3); }, "Accepted a regressing completion");
    expect_error<std::invalid_argument>([&] { (void)ring.reserve(1, 4); }, "Accepted a completed fence");
    ring.retire(5);
    require(!ring.oldest_fence(), "Completed ranges remain live");
    allocate(ring, 1024, 7, {0, 1024});
}

void verify_pending_reservations() {
    ConstantRing ring(1536);
    allocate(ring, 1, 1, {0, 256});
    allocate(ring, 1, 2, {256, 256});
    allocate(ring, 1, 3, {512, 256});
    allocate(ring, 400, 4, {768, 512});
    ring.retire(2);

    require(ring.reserve(400, 6) == ConstantAllocation{0, 512}, "Reservation did not wrap at the end");
    expect_error<std::logic_error>([&] { (void)ring.reserve(1, 6); }, "Accepted overlapping reservations");
    ring.retire(3);
    expect_error<std::invalid_argument>([&] { ring.retire(6); }, "Retired an uncommitted reservation");
    require(ring.oldest_fence() == 4, "An invalid completion changed committed allocations");
    ring.cancel();

    expect_error<std::invalid_argument>([&] { (void)ring.reserve(1, 3); }, "Accepted a regressing fence");
    allocate(ring, 1, 5, {1280, 256});
    ring.retire(5);
    require(ring.reserve(1, 6) == ConstantAllocation{0, 256}, "Empty ring was not reused from its start");
    require(!ring.oldest_fence(), "A tentative reservation was reported as GPU work");
    ring.cancel();
    require(!ring.oldest_fence(), "Canceled reservation remains live");
}

void verify_invalid_sizes() {
    expect_error<std::invalid_argument>([] { ConstantRing ring(0); }, "Accepted zero capacity");
    expect_error<std::invalid_argument>([] { ConstantRing ring(257); }, "Accepted unaligned capacity");
    ConstantRing ring(256);
    expect_error<std::invalid_argument>([&] { (void)ring.reserve(0, 1); }, "Accepted zero allocation size");
    require(!ring.reserve(std::numeric_limits<std::size_t>::max(), 1), "Accepted an overflowing size");
    allocate(ring, 1, 1, {0, 256});
    require(!ring.reserve(1, 2), "Oversize request corrupted ring state");

    constexpr auto capacity = std::numeric_limits<std::size_t>::max() & ~(ConstantRing::alignment - 1);
    ConstantRing large(capacity);
    allocate(large, capacity, 1, {0, capacity});
    require(!large.reserve(1, 2), "Maximum aligned capacity allowed an overlapping range");
}

} // namespace

int main() {
    try {
        verify_wrap_and_retirement();
        verify_pending_reservations();
        verify_invalid_sizes();
        std::cout << "Verified constant ring alignment, wrap, cancellation, and fence retirement\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

#include "project6/descriptor_allocator.hpp"

#include <cstdint>
#include <iostream>
#include <stdexcept>

using namespace project6::rhi;

namespace {

void require(bool cond, const char* msg) {
    if (!cond) {
        throw std::runtime_error(msg);
    }
}

void test_first_fit_and_deterministic_reuse() {
    DescriptorAllocator alloc(8);
    require(alloc.capacity() == 8U && alloc.free_count() == 8U, "initial free count mismatch");

    const auto a = alloc.try_allocate(2U, 0ULL);
    const auto b = alloc.try_allocate(3U, 0ULL);
    const auto c = alloc.try_allocate(3U, 0ULL);
    require(a.has_value() && b.has_value() && c.has_value() && a->index == 0U && b->index == 2U &&
                c->index == 5U,
            "first-fit must hand out sequential lowest ranges");
    require(a->generation == 0U && b->generation == 0U, "initial generation must be zero");
    require(alloc.live_count() == 8U && alloc.free_count() == 0U, "live/free accounting mismatch");
    require(alloc.is_live(*a) && alloc.is_live(*b) && alloc.is_live(*c),
            "fresh leases must validate");
    require(!alloc.try_allocate(1U, 0ULL).has_value(), "a full pool must reject");

    alloc.release(*a, 5ULL);
    require(!alloc.is_live(*a), "a released lease must be stale");
    require(!alloc.try_allocate(2U, 4ULL).has_value(),
            "a released range must not be reused before its fence completes");
    const auto reused = alloc.try_allocate(2U, 5ULL);
    require(reused.has_value() && reused->index == 0U,
            "reuse must take the lowest free index after the fence completes");
    require(reused->generation != a->generation, "reuse must bump the slot generation");
    require(!alloc.is_live(*a) && alloc.is_live(*reused),
            "the stale lease must stay stale while the new lease validates");
    require(alloc.reuse_count() == 1ULL, "reuse must be counted");

    bool threw = false;
    try {
        alloc.release(*a, 6ULL);
    } catch (const std::logic_error&) {
        threw = true;
    }
    require(threw, "releasing a stale lease must be rejected");
}

void test_exact_extent_leases() {
    DescriptorAllocator alloc(16);
    const auto range = alloc.try_allocate(4U, 0ULL);
    require(range.has_value() && range->index == 0U && range->count == 4U, "range allocation");

    // Interior start, shorter count and longer count all describe allocations that never existed,
    // even though the generation value belongs to this live range.
    require(!alloc.is_live(DescriptorLease{1U, 1U, range->generation}),
            "an interior lease must not validate");
    require(!alloc.is_live(DescriptorLease{0U, 2U, range->generation}),
            "a shorter lease must not validate");
    require(!alloc.is_live(DescriptorLease{0U, 5U, range->generation}),
            "a longer lease must not validate");
    bool threw = false;
    try {
        alloc.release(DescriptorLease{1U, 1U, range->generation}, 0ULL);
    } catch (const std::logic_error&) {
        threw = true;
    }
    require(threw, "releasing an interior lease must be rejected");
    require(alloc.live_count() == 4U && alloc.free_count() == 12U,
            "rejected leases must not change the allocator state");
    require(alloc.is_live(*range), "the real lease must still validate");

    // A second allocation from a different range is equally exact.
    const auto second = alloc.try_allocate(2U, 0ULL);
    require(second.has_value(), "second range allocation");
    require(!alloc.is_live(DescriptorLease{second->index + 1U, 1U, second->generation}),
            "an interior lease in another range must not validate");
    alloc.release(*range, 0ULL);
    alloc.release(*second, 0ULL);
    require(alloc.retire(0ULL) == 2U && alloc.live_count() == 0U, "both ranges must retire");
}

void test_coalescing_and_exhaustion() {
    DescriptorAllocator alloc(8);
    const auto a = alloc.try_allocate(2U, 0ULL);
    const auto b = alloc.try_allocate(2U, 0ULL);
    const auto c = alloc.try_allocate(4U, 0ULL);
    require(a.has_value() && b.has_value() && c.has_value() && alloc.free_count() == 0U,
            "three leases must fill the pool");
    require(!alloc.try_allocate(1U, 0ULL).has_value(), "an exhausted pool must reject");

    alloc.release(*a, 1ULL);
    alloc.release(*b, 2ULL);
    require(alloc.retire(1ULL) == 1U, "retire must move only the completed release");
    const auto middle = alloc.try_allocate(2U, 1ULL);
    require(middle.has_value() && middle->index == 0U, "retired range must be reused at its index");
    require(alloc.retire(2ULL) == 1U, "the second release must retire at its fence");
    alloc.release(*middle, 3ULL);
    require(alloc.retire(3ULL) == 1U, "the reused range must retire again");
    const auto merged = alloc.try_allocate(4U, 3ULL);
    require(merged.has_value() && merged->index == 0U,
            "adjacent free ranges must coalesce into one usable run");
    require(alloc.peak_live_count() == 8U, "peak live count must track the full pool");
    require(alloc.release_count() == 3ULL, "release count mismatch");
}

void test_bounds_and_fence_order() {
    DescriptorAllocator alloc(4);
    bool threw = false;
    try {
        alloc.release(DescriptorLease{0U, 5U, 0U}, 0ULL);
    } catch (const std::logic_error&) {
        threw = true;
    }
    require(threw, "a lease outside the managed range must be rejected");

    threw = false;
    try {
        DescriptorAllocator invalid(0U);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    require(threw, "zero capacity must be rejected");

    const auto full = alloc.try_allocate(4U, 0ULL);
    require(full.has_value() && alloc.free_count() == 0U, "a full-pool allocation must succeed");
    require(!alloc.try_allocate(0U, 0ULL).has_value(), "a zero-count request must be rejected");
    alloc.release(*full, 9ULL);
    require(alloc.retire(8ULL) == 0U, "retire must respect the completion fence");
    require(alloc.retire(9ULL) == 1U, "retire must release at the recorded fence");
    require(alloc.free_count() == 4U && alloc.live_count() == 0U, "retired range must be free");
}

} // namespace

int main() {
    try {
        test_first_fit_and_deterministic_reuse();
        test_exact_extent_leases();
        test_coalescing_and_exhaustion();
        test_bounds_and_fence_order();
    } catch (const std::exception& err) {
        std::cerr << "descriptor allocator test failed: " << err.what() << '\n';
        return 1;
    }
    std::cout << "rhi_descriptor_allocator_test passed (first-fit reuse, generations, coalescing, "
                 "fence-gated recycle)\n";
    return 0;
}

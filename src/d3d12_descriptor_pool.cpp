#include "d3d12_descriptor_pool.hpp"

#include <algorithm>
#include <sstream>
#include <stdexcept>

namespace project6::rhi::detail {

namespace {

void check(HRESULT result, const char* message) {
    if (FAILED(result)) {
        std::ostringstream text;
        text << message << " (HRESULT 0x" << std::hex << static_cast<unsigned>(result) << ')';
        throw std::runtime_error(text.str());
    }
}

} // namespace

DescriptorPool::DescriptorPool(ID3D12Device& device, UINT page_capacity, UINT max_pages)
    : device_(&device), page_capacity_(page_capacity), max_pages_(max_pages) {
    if (page_capacity_ == 0U || max_pages_ == 0U) {
        throw std::invalid_argument("Descriptor pool needs a nonzero page capacity and page limit");
    }
    (void)create_page();
}

std::optional<DescriptorPool::Lease> DescriptorPool::try_acquire(UINT count, UINT64 ready_fence) {
    if (count == 0U) {
        return std::nullopt;
    }
    for (std::uint32_t p = 0; p < pages_.size(); ++p) {
        auto& allocator = pages_[p]->allocator;
        if (const auto lease = allocator.try_allocate(count, ready_fence)) {
            peak_live_ = std::max(peak_live_, live_count());
            return Lease{p, lease->index, lease->count, lease->generation};
        }
    }
    if (pages_.size() >= max_pages_) {
        return std::nullopt;
    }
    auto& allocator = create_page().allocator;
    if (const auto lease = allocator.try_allocate(count, ready_fence)) {
        peak_live_ = std::max(peak_live_, live_count());
        return Lease{static_cast<std::uint32_t>(pages_.size() - 1U), lease->index, lease->count,
                     lease->generation};
    }
    return std::nullopt;
}

void DescriptorPool::release(Lease lease, UINT64 retire_fence) {
    if (lease.page >= pages_.size()) {
        throw std::out_of_range("Descriptor page is outside the pool");
    }
    pages_[lease.page]->allocator.release(
        DescriptorLease{lease.index, lease.count, lease.generation}, retire_fence);
}

void DescriptorPool::retire(UINT64 completed_fence) {
    for (auto& p : pages_) {
        (void)p->allocator.retire(completed_fence);
    }
}

D3D12_CPU_DESCRIPTOR_HANDLE DescriptorPool::cpu(Lease lease, UINT offset) const {
    const auto& p = page(lease.page);
    if (static_cast<std::uint64_t>(lease.index) + lease.count + offset > page_capacity_) {
        throw std::out_of_range("Descriptor offset is outside the page");
    }
    auto handle = p.heap->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(lease.index + offset) * p.stride;
    return handle;
}

ID3D12DescriptorHeap* DescriptorPool::heap(std::uint32_t index) const {
    return page(index).heap.Get();
}

std::uint32_t DescriptorPool::capacity() const noexcept {
    return static_cast<std::uint32_t>(pages_.size()) * page_capacity_;
}

std::uint32_t DescriptorPool::live_count() const noexcept {
    std::uint32_t total = 0U;
    for (const auto& p : pages_) {
        total += p->allocator.live_count();
    }
    return total;
}

std::uint32_t DescriptorPool::free_count() const noexcept {
    std::uint32_t total = 0U;
    for (const auto& p : pages_) {
        total += p->allocator.free_count();
    }
    return total;
}

std::uint32_t DescriptorPool::peak_live_count() const noexcept {
    return peak_live_;
}

std::uint64_t DescriptorPool::allocation_count() const noexcept {
    std::uint64_t total = 0;
    for (const auto& p : pages_) {
        total += p->allocator.allocation_count();
    }
    return total;
}

std::uint64_t DescriptorPool::reuse_count() const noexcept {
    std::uint64_t total = 0;
    for (const auto& p : pages_) {
        total += p->allocator.reuse_count();
    }
    return total;
}

std::uint64_t DescriptorPool::release_count() const noexcept {
    std::uint64_t total = 0;
    for (const auto& p : pages_) {
        total += p->allocator.release_count();
    }
    return total;
}

DescriptorPool::Page& DescriptorPool::create_page() {
    if (pages_.size() >= max_pages_) {
        throw std::length_error("Descriptor pool page limit reached");
    }
    auto p = std::make_unique<Page>(page_capacity_);
    // CPU-visible only: the pool is read as a descriptor-copy source into the shader-visible blit
    // table, and D3D12 rejects reading a shader-visible heap on the CPU side.
    const D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, page_capacity_,
                                          D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0};
    check(device_->CreateDescriptorHeap(&desc, IID_PPV_ARGS(p->heap.GetAddressOf())),
          "Create descriptor pool page");
    p->stride = device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    pages_.push_back(std::move(p));
    return *pages_.back();
}

const DescriptorPool::Page& DescriptorPool::page(std::uint32_t index) const {
    if (index >= pages_.size()) {
        throw std::out_of_range("Descriptor page is outside the pool");
    }
    return *pages_[index];
}

} // namespace project6::rhi::detail

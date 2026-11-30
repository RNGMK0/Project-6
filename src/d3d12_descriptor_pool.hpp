#pragma once

#include "project6/descriptor_allocator.hpp"

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace project6::rhi::detail {

/// Native CPU-writable descriptor memory owned by this backend.
///
/// Descriptors live in one or more bounded pages of a CPU-visible CBV/SRV/UAV heap. Each page is
/// handed out by its own `DescriptorAllocator`: first-fit over the managed range, generation-checked
/// release, and recycling only after the fence that used the descriptor completed. A page is created
/// on demand up to `max_pages`, so more than one page's worth of simultaneously live sampled textures
/// is supported without an unbounded heap. It is a descriptor cache, not the binding heap: D3D12 only
/// allows a copy source to be CPU-readable, so the blit copies a cached view into the fence-gated
/// shader-visible table before binding that table.
class DescriptorPool {
public:
    struct Lease {
        std::uint32_t page = 0;
        std::uint32_t index = 0;
        std::uint32_t count = 0;
        std::uint32_t generation = 0;
    };

    DescriptorPool(ID3D12Device& device, UINT page_capacity, UINT max_pages);
    DescriptorPool(const DescriptorPool&) = delete;
    DescriptorPool& operator=(const DescriptorPool&) = delete;

    /// Reserves `count` contiguous descriptors, creating a page when the current ones cannot serve
    /// it. Returns nullopt when pages are exhausted or nothing can be reused yet.
    [[nodiscard]] std::optional<Lease> try_acquire(UINT count, UINT64 ready_fence);
    void release(Lease lease, UINT64 retire_fence);
    void retire(UINT64 completed_fence);

    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE cpu(Lease lease, UINT offset = 0) const;
    [[nodiscard]] ID3D12DescriptorHeap* heap(std::uint32_t page) const;
    [[nodiscard]] std::size_t page_count() const noexcept { return pages_.size(); }

    [[nodiscard]] std::uint32_t capacity() const noexcept;
    [[nodiscard]] std::uint32_t live_count() const noexcept;
    [[nodiscard]] std::uint32_t peak_live_count() const noexcept;
    [[nodiscard]] std::uint32_t free_count() const noexcept;
    [[nodiscard]] std::uint64_t allocation_count() const noexcept;
    [[nodiscard]] std::uint64_t reuse_count() const noexcept;
    [[nodiscard]] std::uint64_t release_count() const noexcept;

private:
    struct Page {
        explicit Page(UINT capacity) : allocator(capacity) {}
        Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;
        UINT stride = 0;
        DescriptorAllocator allocator;
    };

    [[nodiscard]] Page& create_page();
    [[nodiscard]] const Page& page(std::uint32_t index) const;

    ID3D12Device* device_ = nullptr;
    UINT page_capacity_ = 0;
    UINT max_pages_ = 0;
    std::vector<std::unique_ptr<Page>> pages_;
    std::uint32_t peak_live_ = 0;
};

} // namespace project6::rhi::detail

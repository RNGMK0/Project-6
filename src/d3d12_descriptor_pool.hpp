#pragma once

#include "project6/descriptor_allocator.hpp"

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <optional>

namespace project6::rhi::detail {

/// Native CPU-writable descriptor memory owned by this backend.
///
/// One shader-visible CBV/SRV/UAV heap whose descriptors are handed out by `DescriptorAllocator`:
/// allocation is first-fit over the managed range, release is generation-checked and only recycled
/// after the fence that used the descriptor has completed, and `cpu`/`gpu` address live descriptors
/// so callers can write views and bind tables directly instead of rebuilding a private heap.
class DescriptorPool {
public:
    DescriptorPool(ID3D12Device& device, UINT capacity);
    DescriptorPool(const DescriptorPool&) = delete;
    DescriptorPool& operator=(const DescriptorPool&) = delete;

    /// Reserves `count` contiguous descriptors; nullopt when nothing can be reused yet.
    [[nodiscard]] std::optional<DescriptorLease> try_acquire(UINT count, UINT64 ready_fence);
    void release(DescriptorLease lease, UINT64 retire_fence);
    void retire(UINT64 completed_fence);

    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE cpu(std::uint32_t index) const;
    [[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE gpu(std::uint32_t index) const;
    [[nodiscard]] ID3D12DescriptorHeap* heap() const noexcept;
    [[nodiscard]] const DescriptorAllocator& allocator() const noexcept { return allocator_; }

private:
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap_;
    UINT stride_ = 0;
    DescriptorAllocator allocator_;
};

} // namespace project6::rhi::detail

#pragma once

#include <windows.h>
#include <d3d12.h>
#include <wrl/client.h>

#include <span>
#include <vector>

namespace project6::rhi::detail {

// The caller owns the queue, serializes access, and drains it before destroying the slots.
// Write only the slot returned by next_slot(), then commit its fence and resources before submitting.
class D3D12DescriptorSlots {
public:
    D3D12DescriptorSlots(ID3D12Device& device, UINT slot_count, UINT resources_per_slot, UINT samplers_per_slot);
    D3D12DescriptorSlots(const D3D12DescriptorSlots&) = delete;
    D3D12DescriptorSlots& operator=(const D3D12DescriptorSlots&) = delete;

    // A zero fence denotes a slot ready for recording. Report observed completion via retire().
    [[nodiscard]] UINT64 next_fence() const noexcept;
    [[nodiscard]] UINT64 slot_fence(UINT slot) const;
    [[nodiscard]] UINT next_slot() const;
    void commit(UINT64 fence, std::span<ID3D12Resource* const> resources);
    void retire(UINT64 completed_fence);

    [[nodiscard]] ID3D12DescriptorHeap* resource_heap() const noexcept;
    [[nodiscard]] ID3D12DescriptorHeap* sampler_heap() const noexcept;
    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE resource_cpu(UINT slot, UINT offset = 0) const;
    [[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE resource_gpu(UINT slot, UINT offset = 0) const;
    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE sampler_cpu(UINT slot, UINT offset = 0) const;
    [[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE sampler_gpu(UINT slot, UINT offset = 0) const;

private:
    struct Heap {
        Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> native;
        UINT stride = 0;
        UINT descriptors_per_slot = 0;
    };

    struct Slot {
        std::vector<Microsoft::WRL::ComPtr<ID3D12Resource>> resources;
        UINT64 fence = 0;
    };

    static Heap create_heap(ID3D12Device& device, D3D12_DESCRIPTOR_HEAP_TYPE type, UINT slots, UINT per_slot);
    [[nodiscard]] UINT advance(UINT slot) const noexcept;
    [[nodiscard]] UINT descriptor_index(const Heap& heap, UINT slot, UINT offset) const;
    [[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE cpu(const Heap& heap, UINT slot, UINT offset) const;
    [[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE gpu(const Heap& heap, UINT slot, UINT offset) const;

    Heap resources_;
    Heap samplers_;
    std::vector<Slot> slots_;
    UINT next_ = 0;
    UINT oldest_ = 0;
    UINT active_ = 0;
    UINT64 committed_fence_ = 0;
    UINT64 completed_fence_ = 0;
};

} // namespace project6::rhi::detail

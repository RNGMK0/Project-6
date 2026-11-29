#include "d3d12_descriptor_slots.hpp"

#include <limits>
#include <sstream>
#include <stdexcept>

namespace project6::rhi::detail {

D3D12DescriptorSlots::D3D12DescriptorSlots(
    ID3D12Device& device, UINT slot_count, UINT resources_per_slot, UINT samplers_per_slot)
    : resources_(create_heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, slot_count, resources_per_slot)),
      samplers_(create_heap(device, D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, slot_count, samplers_per_slot)),
      slots_(slot_count) {}

UINT64 D3D12DescriptorSlots::next_fence() const noexcept {
    return slots_[next_].fence;
}

UINT64 D3D12DescriptorSlots::slot_fence(UINT slot) const {
    if (slot >= slots_.size()) {
        throw std::out_of_range("Invalid D3D12 descriptor slot");
    }
    return slots_[slot].fence;
}

UINT D3D12DescriptorSlots::next_slot() const {
    if (next_fence() != 0) {
        throw std::logic_error("D3D12 descriptor slot is still in flight");
    }
    return next_;
}

void D3D12DescriptorSlots::commit(UINT64 fence, std::span<ID3D12Resource* const> resources) {
    if (fence <= committed_fence_ || fence <= completed_fence_ || fence == (std::numeric_limits<UINT64>::max)()) {
        throw std::invalid_argument("D3D12 descriptor submission fence must increase");
    }
    auto& slot = slots_[next_slot()];
    slot.resources.reserve(resources.size());
    for (auto* resource : resources) {
        if (resource) {
            slot.resources.emplace_back(resource);
        }
    }
    slot.fence = fence;
    committed_fence_ = fence;
    next_ = advance(next_);
    ++active_;
}

void D3D12DescriptorSlots::retire(UINT64 completed_fence) {
    if (completed_fence < completed_fence_ || completed_fence == (std::numeric_limits<UINT64>::max)()) {
        throw std::invalid_argument("Invalid D3D12 descriptor completion fence");
    }
    while (active_ != 0 && slots_[oldest_].fence <= completed_fence) {
        auto& slot = slots_[oldest_];
        slot.resources.clear();
        slot.fence = 0;
        oldest_ = advance(oldest_);
        --active_;
    }
    completed_fence_ = completed_fence;
}

ID3D12DescriptorHeap* D3D12DescriptorSlots::resource_heap() const noexcept {
    return resources_.native.Get();
}

ID3D12DescriptorHeap* D3D12DescriptorSlots::sampler_heap() const noexcept {
    return samplers_.native.Get();
}

D3D12_CPU_DESCRIPTOR_HANDLE D3D12DescriptorSlots::resource_cpu(UINT slot, UINT offset) const {
    return cpu(resources_, slot, offset);
}

D3D12_GPU_DESCRIPTOR_HANDLE D3D12DescriptorSlots::resource_gpu(UINT slot, UINT offset) const {
    return gpu(resources_, slot, offset);
}

D3D12_CPU_DESCRIPTOR_HANDLE D3D12DescriptorSlots::sampler_cpu(UINT slot, UINT offset) const {
    return cpu(samplers_, slot, offset);
}

D3D12_GPU_DESCRIPTOR_HANDLE D3D12DescriptorSlots::sampler_gpu(UINT slot, UINT offset) const {
    return gpu(samplers_, slot, offset);
}

D3D12DescriptorSlots::Heap D3D12DescriptorSlots::create_heap(
    ID3D12Device& device, D3D12_DESCRIPTOR_HEAP_TYPE type, UINT slots, UINT per_slot) {
    if (slots == 0 || per_slot > (std::numeric_limits<UINT>::max)() / slots) {
        throw std::invalid_argument("Invalid D3D12 descriptor slot capacity");
    }
    if (per_slot == 0) {
        return {};
    }
    const D3D12_DESCRIPTOR_HEAP_DESC desc{type, slots * per_slot, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    Heap heap;
    const auto result = device.CreateDescriptorHeap(&desc, IID_PPV_ARGS(heap.native.GetAddressOf()));
    if (FAILED(result)) {
        std::ostringstream message;
        message << "Create shader-visible descriptor heap failed (HRESULT 0x" << std::hex
                << static_cast<UINT>(result) << ')';
        throw std::runtime_error(message.str());
    }
    heap.stride = device.GetDescriptorHandleIncrementSize(type);
    heap.descriptors_per_slot = per_slot;
    return heap;
}

UINT D3D12DescriptorSlots::advance(UINT slot) const noexcept {
    return slot + 1u == slots_.size() ? 0u : slot + 1u;
}

UINT D3D12DescriptorSlots::descriptor_index(const Heap& heap, UINT slot, UINT offset) const {
    if (slot >= slots_.size() || offset >= heap.descriptors_per_slot) {
        throw std::out_of_range("Invalid D3D12 descriptor slot or offset");
    }
    return slot * heap.descriptors_per_slot + offset;
}

D3D12_CPU_DESCRIPTOR_HANDLE D3D12DescriptorSlots::cpu(const Heap& heap, UINT slot, UINT offset) const {
    const auto index = descriptor_index(heap, slot, offset);
    auto handle = heap.native->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(index) * heap.stride;
    return handle;
}

D3D12_GPU_DESCRIPTOR_HANDLE D3D12DescriptorSlots::gpu(const Heap& heap, UINT slot, UINT offset) const {
    const auto index = descriptor_index(heap, slot, offset);
    auto handle = heap.native->GetGPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<UINT64>(index) * heap.stride;
    return handle;
}

} // namespace project6::rhi::detail

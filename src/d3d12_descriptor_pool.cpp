#include "d3d12_descriptor_pool.hpp"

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

DescriptorPool::DescriptorPool(ID3D12Device& device, UINT capacity) : allocator_(capacity) {
    const D3D12_DESCRIPTOR_HEAP_DESC desc{D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, capacity,
                                          D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, 0};
    check(device.CreateDescriptorHeap(&desc, IID_PPV_ARGS(heap_.GetAddressOf())),
          "Create shader-visible descriptor pool");
    stride_ = device.GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
}

std::optional<DescriptorLease> DescriptorPool::try_acquire(UINT count, UINT64 ready_fence) {
    return allocator_.try_allocate(count, ready_fence);
}

void DescriptorPool::release(DescriptorLease lease, UINT64 retire_fence) {
    allocator_.release(lease, retire_fence);
}

void DescriptorPool::retire(UINT64 completed_fence) {
    (void)allocator_.retire(completed_fence);
}

D3D12_CPU_DESCRIPTOR_HANDLE DescriptorPool::cpu(std::uint32_t index) const {
    if (index >= allocator_.capacity()) {
        throw std::out_of_range("Descriptor index is outside the pool");
    }
    auto handle = heap_->GetCPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<SIZE_T>(index) * stride_;
    return handle;
}

D3D12_GPU_DESCRIPTOR_HANDLE DescriptorPool::gpu(std::uint32_t index) const {
    if (index >= allocator_.capacity()) {
        throw std::out_of_range("Descriptor index is outside the pool");
    }
    auto handle = heap_->GetGPUDescriptorHandleForHeapStart();
    handle.ptr += static_cast<UINT64>(index) * stride_;
    return handle;
}

ID3D12DescriptorHeap* DescriptorPool::heap() const noexcept {
    return heap_.Get();
}

} // namespace project6::rhi::detail

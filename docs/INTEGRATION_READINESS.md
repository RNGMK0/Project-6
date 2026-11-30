# Integration readiness package (M18)

What Codex's integration module can rely on **today** from `native-memory`
(`D:\Project 6\rhi-memory`, branch `native-memory`), what is verified, and what is still open. This
file is a contract summary; the normative details are in `docs/MEMORY_ARCHITECTURE.md` §5–§9 and
`HANDOFF_MEMORY.md`.

Nothing here modifies `D:\Project 6\rhi-integration`. Shared-contract changes are announced in
`D:\Project 6\rhi-integration\docs\AGENT_COORDINATION.md`; the memory layer added no requirement on
the bridge's existing resource-ID, address or fence APIs.

## Stable surface

| Need | Call | Guarantee |
| --- | --- | --- |
| Guest-visible CPU memory | `project6::memory::CpuOwnedMemory(bytes, alignment, guard)` | `VirtualAlloc` reservation, power-of-two alignment, optional guard page, no fabricated GPU pointers |
| GPU-only buffers / textures | `Device::create_buffer`, `create_texture2d` | placed suballocation, chunk returned only behind the two-queue quiescence proof |
| Transient uploads | `Device::upload`, `Device::enqueue_upload` | one bounded staging ring on the COPY queue; fallbacks counted in `MemoryStats::staging_fallback_allocations` |
| Per-frame rewritten buffers | `Device::create_mapped_upload_buffer` + `mark_dirty`/`flush` | persistent mapping, no CPU shadow of GPU-local memory |
| Reads | `Device::readback` (after `wait_fence`/`wait_idle`) | byte-exact, format-aware, mip-explicit |
| Large / partial textures | `Device::create_streaming_texture2d(w,h,format,resident_mips)` | mips `[resident_mips, n)` always resident; high-resolution mips evictable |
| Reclaim VRAM at a frame boundary | `Device::evict_texture_mips` | drains both queues, returns the block, reports bytes; tail stays sampleable |
| Restore mips | `promote_texture_mips` + `stream_texture_mips` (+ `wait_copy_fence`) | promotion allocates with undefined contents; the batch copies into staging before returning and reports the COPY fence |
| Budget pressure | `trim_vram_to_budget` | evicts unpinned streaming textures' high mips by LRU to 85% of budget, then whole-heap trim; pinned textures never touched |
| Monitoring | `memory_stats`, `performance_snapshot` | identity `heap_allocated + heap_free == heap_capacity`; per-interval COPY/upload/stream/eviction counters and frame rate |

## Invariants the caller can test against

- `heap_allocated_bytes + heap_free_bytes == heap_capacity_bytes` after every operation, including
  eviction, promotion and chunk retirement (asserted in the device test and the soak).
- A chunk is released only after both queues completed past the last submitted sequence at the
  moment it emptied.
- An evicted mip's read/upload/copy/barrier raises `std::logic_error`; a blit or `present` of an
  evicted streaming texture clamps to the first resident mip and is counted.
- Every `stream_texture_mips` payload is copied into the staging ring before the call returns; the
  caller's buffer may be freed immediately after.
- `Device` is externally serialized: hold one mutex across calls if several threads use it.
  `ScarlettRhiBridge` already does.

## Verification (reproducible)

```powershell
cmake -S . -B build-memory -A x64 -DCMAKE_CXX_FLAGS="/W4 /WX /EHsc /GR"
cmake --build build-memory --config Release --parallel
ctest --test-dir build-memory -C Release --output-on-failure

# Hardware must go through the shared lease (exit 75 = busy, keep doing WARP work)
& 'D:\Project 6\rhi-integration\tools\with-gpu-lock.ps1' `
    'D:\Project 6\rhi-memory\build-memory\Release\rhi_memory_manager_test.exe' --hardware --validate
& 'D:\Project 6\rhi-integration\tools\with-gpu-lock.ps1' `
    'D:\Project 6\rhi-memory\build-memory\Release\rhi_memory_manager_test.exe' --hardware --validate --soak 30
& 'D:\Project 6\rhi-integration\tools\with-gpu-lock.ps1' `
    'D:\Project 6\rhi-memory\build-memory\Release\p6_scarlett_abi_test.exe' --hardware --validate
```

Recorded on this machine: `ctest -C Release` 18/18 on WARP; hardware memory-manager, correctness,
transfer, Scarlett ABI and replay runs with GPU-based validation; a 2,543-cycle validated 10 s soak
(the mode takes any duration up to 3600 s). The decoder benchmark is
`p6_xbox_texture_layout_test.exe --bench`.

## Open, explicitly

- **M8 native descriptor management — shipped**: SRVs are allocated from a backend-managed
  shader-visible pool (`DescriptorAllocator`/`DescriptorPool`), versioned per texture, reused while
  unchanged, and rebound after evict/promote; `MemoryStats` reports pool usage. The pool is fixed at
  256 descriptors and is not exposed as a caller-facing descriptor API (integration still goes
  through the blit/root-signature path and `D3D12DescriptorSlots`).
- **M9 persistent pipeline cache — shipped**: the blit PSO is keyed over root signature, shader
  bytecode, format state and adapter identity, wrapped in a versioned/checksummed envelope and stored
  at a deterministic path (`DeviceOptions::pipeline_cache_path`). Missing, corrupt or mismatched blobs
  are rejected before use and the PSO recompiles. `Device::pipeline_cache_stats()` reports
  hits/misses/rebuilds; `export_blit_pipeline_cache()` returns the same envelope. The blit pipeline
  is currently the only cached PSO; the cache is consulted on first blit/export, not at construction.
- **M10 command submission**: COPY queue, cross-queue waits and fence-guarded retirement exist; no
  batching/reordering work here.
- **M11 native resource correctness**: formats, reinterpret copies and mip-clamped SRVs exist; no new
  format work in this mission.
- **M12 PC graphics settings**: not started.
- **M13 DLSS / upscalers**: not started; no vendor SDK is present in this repository.
- **M15 VIctory comparison**: blocked — no matched reference route or full VIctory logs in scope.
- **M17 memory footprint reduction**: not started.
- Mip streaming is a caller policy: the tail is fixed at creation, and nothing restores mips
  automatically. Pinning is the only protection from budget eviction; touch what is on screen.

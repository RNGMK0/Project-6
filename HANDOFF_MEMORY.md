# HANDOFF_MEMORY.md — native memory, allocator and streaming workstream

This worktree (`D:\Project 6\rhi-memory`, branch `native-memory`) owns everything below the RHI
integration boundary that Codex is building in `D:\Project 6\rhi-integration`
(`rage-native-integration`):

- native memory management (CPU-owned, GPU-local, upload, readback, persistent mapped),
- the D3D12 heap suballocator, residency and budget accounting,
- streaming/staging and the `xmem`/UMA adaptation,
- correctness and stability of the copy queue, fences and resource lifetime,
- `HANDOFF_MEMORY.md` and `docs/MEMORY_ARCHITECTURE.md`.

It does **not** own engine ABI reconstruction, detour placement, shader conversion or live RAGE
integration. Do not duplicate those here; consume the interfaces documented below instead.

## Build and verify (separate build directory, never Codex's)

```powershell
cmake -S . -B build-memory -A x64 -DCMAKE_CXX_FLAGS="/W4 /WX /EHsc /GR"
cmake --build build-memory --config Release --parallel
ctest --test-dir build-memory -C Release --output-on-failure
.\build-memory\Release\rhi_memory_manager_test.exe --hardware --validate
.\build-memory\Release\p6_scarlett_abi_test.exe --hardware --validate
```

From Git Bash keep `MSYS2_ARG_CONV_EXCL='*'` on the configure line so `/W4` is not path-mangled.

## Current status

| Area | State |
| --- | --- |
| Async COPY queue + bounded UPLOAD staging ring | Implemented; cross-queue `Queue::Wait` on exact copy values, bounded fallback counted in stats. |
| Heap suballocator | Implemented; 64 KiB-aligned chunks, address-ordered best fit, coalescing free, strict double-free/overlap rejection, per-chunk and aggregate free statistics. |
| Residency / mip tail / budget trim | Implemented; `MakeResident`/`Evict`, LRU trim to 85% of the DXGI budget, pinned resources protected, mip-tail clamp. |
| XMem adaptation (G1–G3) | Implemented on the same page table, staging ring, suballocator and residency table. Tools memory and the CRT arena remain opt-in because a retail PC has neither. |
| Memory contracts | `project6::memory::CpuOwnedMemory` (VirtualAlloc, alignment, guard page), `DirtyRegionTracker`, `Device::create_mapped_upload_buffer`/`create_mapped_readback_buffer`, `Device::readback(MappedBuffer)`. |
| Correctness audit | Fence-event sharing, partial-allocation rollback, chunk geometry, free-list corruption, index overflow, unbounded deferred frees, usage under-reporting and mip-clamp underflow fixed with regression tests. |

## Interfaces the integration module should call

Full contract table and ordering rules: `docs/MEMORY_ARCHITECTURE.md` §5.

1. Guest pointers the title dereferences directly must come from
   `project6::memory::CpuOwnedMemory` (or the `xmem_*` arena), never from a D3D12 GPU virtual address.
2. GPU-only data: `Device::create_buffer` / `create_texture2d`.
3. Transient uploads: `Device::upload` / `enqueue_upload` (single bounded ring; do not build a second
   staging ring).
4. Per-frame rewritten buffers: `Device::create_mapped_upload_buffer`, write through `data()`, then
   `mark_dirty`, `flush`, submit.
5. Reads: `Device::readback` or `readback(MappedBuffer)` only after `wait_fence`/`wait_idle`.
6. Residency: `set_texture_pinned`/`set_buffer_pinned`, `xmem_lock_pages`, `trim_vram_to_budget`; read
   `memory_stats()` for budget, heap fragmentation and staging counters.
7. `Device` is externally serialized. `ScarlettRhiBridge` already holds one mutex across its calls; if
   the runtime module calls `Device` from several threads it must provide that serialization itself.

## Known gaps (explicit, not approximated)

- Empty heap chunks are not yet returned to the driver; that needs a quiescence proof for placed
  resources. `empty_heap_chunk_count` reports them today.
- Chunk growth uses the fixed `heap_chunk_bytes` default; size classes are not implemented.
- Devkit tools memory and the CRT arena exist only when configured
  (`xmem_tools_working_set_bytes`, `xmem_arena_base`/`xmem_arena_span`); unconfigured calls raise
  `std::logic_error` by design.
- No VIctory memory/transfer baseline exists in this repository, so none is claimed here.
- Wave64/FSSM lowering, PRIV decoding, the runtime module and a first game-generated frame are Codex's
  workstream and require the title binary in an authorized offline session.

## Verification recorded for this branch

- Clean `/W4 /WX /EHsc /GR` Release build of the whole tree.
- `ctest -C Release`: **15/15 passed** on WARP (2.76 s), including the extended
  `rhi.warp.memory_manager` (allocator hardening, dirty tracking, CPU-owned pages and guard page,
  mapped-buffer GPU visibility, heap accounting reconciliation).
- Hardware on RTX 3050 Laptop (PCI `10de:25a2`, subsystem `13b61462`):
  `rhi_memory_manager_test --hardware --validate` and `p6_scarlett_abi_test --hardware --validate`
  both passed; GPU-based validation reports errors by throwing, so reaching the pass line means zero
  recorded D3D12 errors. No new timing measurements were taken on this branch.

# HANDOFF_MEMORY.md — native memory, allocator and streaming workstream

## Current foundation on main

Deferred mip retirement landed in [PR #10](https://github.com/RNGMK0/Project-6/pull/10)
as `4009a33`. The consolidated code baseline is `07247fc`. RTX validation
covered old backing lifetime, pinned residency, initialized mip selection,
and actual reclaimed bytes. The final candidate reclaimed 4,718,592 bytes
over 12 rounds with zero full queue drains.
[Consolidated verification](HANDOFF_PR_INTEGRATION.md)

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
| Heap suballocator | Implemented; 64 KiB-aligned chunks, address-ordered best fit, coalescing free, strict double-free/overlap rejection, **size-class chunk sizing** (ladder derived from `heap_chunk_bytes`, dedicated chunks for oversized requests), **empty-chunk reclamation behind a two-queue quiescence proof**, per-chunk/per-class/aggregate statistics. |
| Residency / mip tail / budget trim | Implemented; `MakeResident`/`Evict`, LRU trim to 85% of the DXGI budget, pinned resources protected, mip-tail clamp. **Mip streaming** (`create_streaming_texture2d`) splits a chain into an evictable high-resolution resource and an always-resident tail; `evict_texture_mips` returns the high-mip bytes and `promote_texture_mips` reallocates them for re-upload. |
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
6. Residency and capacity: `set_texture_pinned`/`set_buffer_pinned`, `xmem_lock_pages`,
   `trim_vram_to_budget` (which evicts unpinned streaming textures' high-resolution mips by LRU
   before whole-heap trimming, and never evicts a pinned texture); read `memory_stats()` for budget,
   fragmentation, size-class and staging counters. Touch what is on screen — the policy has no
   visibility input of its own. Heap capacity does not shrink the instant a resource dies: call
   `reclaim_empty_heap_chunks()` after a drain when VRAM must actually go back to the driver, and do
   not hold a `Texture2D`/`Buffer` past the point where its chunk should become recoverable.
7. Streaming textures: build large or partially-resident sampled textures with
   `create_streaming_texture2d(w, h, format, resident_mips)`. `evict_texture_mips` releases the
   high-resolution resource (real bytes, drained first) and keeps the tail sampleable;
   `promote_texture_mips` reallocates it with undefined contents, so re-upload the mips you need
   before sampling them. `stream_texture_mips` batches those re-uploads on the COPY queue (promoting
   first when needed) and returns the fence, which `wait_copy_fence` observes without draining the
   direct queue. Reading or uploading an evicted mip raises `std::logic_error`; a blit of an evicted
   texture clamps to the first resident mip and is counted in `mip_clamped_blit_count`.
8. `Device` is externally serialized. `ScarlettRhiBridge` already holds one mutex across its calls; if
   the runtime module calls `Device` from several threads it must provide that serialization itself.

## Known gaps (explicit, not approximated)

- Reclamation is whole-chunk and conservative by construction: a chunk that empties is held until
  both queues completed past the last submitted sequence at that moment, and a chunk holding one
  long-lived resource is never released even if the rest of it is idle.
- Mip eviction is explicit and frame-boundary: `trim_vram_to_budget` evicts cold unpinned streaming
  textures before whole-heap trimming, but choosing which textures to stream back remains the
  caller's policy. `promote_texture_mips` allocates the resource without fetching contents.
- Descriptor memory is a paged CPU-visible cache (256 entries per page, up to 16 pages) feeding the
  shader-visible blit table; exhaustion drains the queues and then raises instead of growing further.
- Pipeline cache: the blit PSO is the only cached PSO; the cache is consulted when the pipeline is
  prepared (first blit/export), and two processes writing the same path race on the atomic replace
  (one valid envelope survives, libraries are not merged).
- No compaction/defragmentation, and a dedicated oversized chunk is not split into smaller classes.
- `Device` has no public COPY-queue fence getter; reclamation observes both queues internally and
  callers that need copy completion use `wait_idle`.
- Devkit tools memory and the CRT arena exist only when configured
  (`xmem_tools_working_set_bytes`, `xmem_arena_base`/`xmem_arena_span`); unconfigured calls raise
  `std::logic_error` by design.
- No VIctory memory/transfer baseline exists in this repository, so none is claimed here.
- Wave64/FSSM lowering, PRIV decoding, the runtime module and a first game-generated frame are Codex's
  workstream and require the title binary in an authorized offline session.

## Verification recorded for this branch

- Clean `/W4 /WX /EHsc /GR` Release build of the whole tree.
- `ctest -C Release`: **18/18 passed** on WARP (adds `rhi.descriptor_allocator` and `rhi.pipeline_cache`; the blit-pipeline cache and the paged descriptor pool are covered on WARP and hardware).
- `rhi_correctness_test --warp --validate` and `--hardware --validate`: passed, including the
  persistent pipeline-cache sequence (fresh compile, device recreate with a disk hit, corrupt and
  truncated blob rebuilds, repaired-file hit). `rhi.heap_allocator` covers the portable allocator
  rules (hardening, exact size-class placement and per-class accounting, the fence-quiescence matrix
  for withholding vs. allowing reclamation, dirty tracking, CPU-owned pages and guard page); the
  extended `rhi.warp.memory_manager` adds mapped-buffer GPU visibility, heap accounting
  reconciliation, device-level empty-chunk reclamation   and the mip-streaming eviction/promotion
  and asynchronous batching cases (eviction with a COPY upload still in flight, byte-exact tail
  reads, clamped blit, promotion, a batch that promotes first, COPY-fence-only completion, and a
  blit that samples a just-streamed mip through the cross-queue dependency).
- Hardware on RTX 3050 Laptop (PCI `10de:25a2`, subsystem `13b61462`):
  `rhi_memory_manager_test --hardware --validate` (run twice, including the device-level case that a
  chunk is withheld while a 32 MiB upload is outstanding and reclaimed after `wait_idle`),
  `p6_scarlett_abi_test --hardware --validate` and `rhi_transfer_test --hardware --validate` all
  passed; GPU-based validation reports errors by throwing, so reaching the pass line means zero
  recorded D3D12 errors. No new timing measurements were taken on this branch.

## Last pushed state (native-memory)

- Branch `native-memory`, worktree `D:\Project 6\rhi-memory`; local-only recovery location
  `D:\Project 6\rhi-memory-recovery\20261130-091552`.
- Verified and pushed head: `02154f5` (`docs(handoff): record the M9/M10/M11 pushed state and PR
  blocker`). Remote `origin/native-memory` reports the same SHA; the compare view at
  `https://github.com/RNGMK0/Project-6/compare/main...native-memory` reports `Able to merge` with 36
  commits and 24 files changed on top of `main`.
- `f2a47b8` is M9 (persistent blit PSO cache, versioned envelope, corrupt/truncate rebuild, reload).
  `9949e5c` is the M10/M11 slice (streaming preflight, one-submission batched mip copies, exact-extent
  descriptor leases, paged descriptor memory past 256 live sampled textures).

- Branch `native-memory`, worktree `D:\Project 6\rhi-memory`; local-only work preserved at
  `D:\Project 6\rhi-memory-recovery\20261130-091552` (binary-capable patches, bundle, untracked
  copies and SHA-256 inventory).
- `f2a47b8`: M9 persistent pipeline cache, plus the M8 descriptor-pool visibility fix its validation
  exposed (the pool is now CPU-visible because D3D12 rejects a shader-visible heap as a copy source).
- `9949e5c`: M10/M11 slice — streaming preflight with no side effects on rejection, one-submission
  batched mip copies, exact-extent descriptor leases, and paged descriptor memory past 256 live
  sampled textures.
- Verified on `9949e5c`: clean `/W4 /WX /EHsc /GR` build, `ctest -C Release` 18/18 on WARP,
  `rhi_correctness_test --warp --validate`, and under the shared GPU lease
  `rhi_memory_manager_test --hardware --validate --soak 10` (2,309 cycles),
  `rhi_correctness_test --hardware --validate`, `rhi_blit_stress --hardware 3 4` on the RTX 3050
  Laptop (PCI `10de:25a2`, subsystem `13b61462`).
- Draft PR from `native-memory` to `main`: **blocked on GitHub tooling**. This machine has no `gh` CLI
  and no `GH_TOKEN`/`GITHUB_TOKEN`, so the PR cannot be created programmatically here; the branch is
  already pushed and the compare view reports `Able to merge`.
- Actual PR creation walk-through (do this from a signed-in GitHub session or after adding the token):
  1. open
     `https://github.com/RNGMK0/Project-6/compare/main...native-memory`;
  2. if GitHub shows `Checking mergeability...` instead of the confirmed mergeability badge, wait a
     minute and refresh (repo-rate-limited background check);
  3. from a signed-in account, click **Compare across forks** / **Create pull request** with base
     `main` and compare `native-memory`;
  4. set the PR title to `Native memory workstream: M8–M18 RHI / memory changes` (or keep the existing
     PR #5 open and untouched — `native-memory` already contains its merge from `main`);
  5. do **not** rebase/squash onto `main` by hand, and do **not** run `git push --force` onto
     `native-memory`.
- PR #5 (`Bring up the build-locked native RAGE integration`, open, not a draft) is untouched and must
  stay separate from this branch.
- Next action on this machine (after the PR is created, or for the next local pass): remove the global
  drains in `evict_streaming_head` and budget trimming in favour of targeted last-use DIRECT/COPY
  fences with a test that unrelated queued work no longer blocks retirement; then complete the M17
  measurement baseline (live bytes, heap capacity, fragmentation, staging/fallback peaks, descriptor
  pressure, DXGI usage/budget, process footprint) on the RTX 3050.

## Eviction resumed on current main (2026-11-30)

Branch `eviction/deferred-mip-retirement-final` (worktree
`D:\Project 6\rhi-eviction-final`) replays the recovered work onto `main`
`ea47330`. `1ce2b9d` (merged PR #6) has the same tree as the old checkpoint
base `b2ed473`, so the replay is directly comparable.

- `ecd98bc`: recovered asynchronous streaming eviction (`5e0b275`). The five
  `src/d3d12_device.cpp` conflicts take the per-head/per-tail Direct and Copy
  fence tracking and `record_direct` calls, while keeping `bool pinned`, the
  `b2ed473` `mip_valid` assignments in copy, copy-reinterpret, clear and blit,
  and the `require_resident_mip` bounds check.
- `b0e1fd3`: physical mip retirement after the deferred fences (`02806c3`).
- New regression `test_deferred_eviction_lifetime`: eviction returns with a
  pre-eviction draw and unrelated COPY work pending; the already-submitted
  draw still reads the old high-resolution backing; a later draw samples the
  resident tail; the unrelated copy lands intact; the old allocation leaves
  heap accounting only after completion, and the tail survives.

Verification on `ea47330` + `ecd98bc` + `b0e1fd3` + the regression:

```text
strict x64 MSVC 19.44 Release /W4 /WX /EHsc /GR : clean
ctest -C Release                                : 23/23 passed
rhi_memory_manager_test --warp --validate        : passed
rhi_memory_manager_test --hardware --validate    : passed on RTX 3050 Laptop (10de:25a2)
rhi_memory_manager_test --hardware --bench-eviction : 12 rounds, 0 full drains,
  evict_p50 0.0019 ms, max 0.0068 ms, 4,718,592 bytes reclaimed
WARP benchmark                                  : 12 rounds, 0 full drains,
  evict_p50 0.0072 ms, max 0.0103 ms, 4,718,592 bytes reclaimed
```

The preserved baseline measured 12 full drains with median 0.0087 ms (WARP)
and 0.0045 ms (RTX) before deferred retirement. The replayed branch keeps
zero full drains and lower medians.

### Verified tip (2026-11-30)

- Branch `eviction/deferred-mip-retirement-final`.
- Verified code tip: `a5f87125d7d75ba44bf0293d3d02d4ed56f0c1c0` (`ecd98bc` +
  `b0e1fd3` + the deferred-lifetime regression).
- This handoff edit itself is a documentation-only follow-up on that tip; CI
  also runs on the follow-up branch head.
- Commands actually run: strict x64 MSVC 19.44 Release build
  `/W4 /WX /EHsc /GR`; `ctest --test-dir build-eviction-final -C Release
  --output-on-failure` -> **23/23 passed**;
  `rhi_memory_manager_test --warp --validate` -> passed;
  `rhi_memory_manager_test --hardware --validate` -> passed on RTX 3050 Laptop;
  `rhi_memory_manager_test --warp --bench-eviction` and
  `--hardware --bench-eviction` -> 12 rounds, 0 full drains, 4,718,592 bytes
  reclaimed.
- CI on the verified tip: [run 46402407935](https://github.com/RNGMK0/Project-6/actions/runs/46402407935),
  `warp` completed successfully.
- Live branch tip and its CI: `git rev-parse
  eviction/deferred-mip-retirement-final` and
  https://github.com/RNGMK0/Project-6/actions?query=branch%3Aeviction%2Fdeferred-mip-retirement-final
  (stable, always resolves to the current head).
- PR #10 has landed. Base future allocator and streaming work on the
  consolidated main foundation documented above.

### Integration delivery verification

The replay code at `622b5fe` is based on current main `ea47330`.
A fresh x64 MSVC Release build with `/W4 /WX /EHsc /GR` passed 23/23 CTests
and 27/27 Python validator tests. The shared RTX 3050 Laptop lease covered
correctness, memory, transfer, texture replay, Scarlett ABI and hidden
presentation checks. The five-second soak finished 1,148 streaming cycles.
The 12-round deferred eviction benchmark recorded zero full queue drains,
4,718,592 bytes reclaimed, and 0.0062 ms median eviction. The regression
checks the old backing against an already-submitted draw, the resident
tail against a subsequent draw and heap accounting after the actual fences.

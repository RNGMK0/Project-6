# MISSION_TASKS.md — native memory workstream (18 milestones)

Branch `native-memory`, worktree `D:\Project 6\rhi-memory`. This file is the **source of truth**
for what remains. After every pass: update the status, record the evidence, commit, push, then take
the next unchecked item that is actionable. A milestone is only `[x]` when the code, the tests and
(or) the recorded hardware run back it up — not because a previous session said it was done.

Codex's worktree `D:\Project 6\rhi-integration` (`rage-native-integration`) owns engine ABI,
detours, shader lowering and live integration. Nothing here duplicates that. Hardware runs go
through the shared GPU lease:
`powershell -NoProfile -File "D:\Project 6\rhi-integration\tools\with-gpu-lock.ps1" <exe> ...`
(exit 75 = lease busy; keep doing portable/WARP work instead).

## Roadmap

- [x] **M1 — Comprehensive correctness audit**
- [x] **M2 — Unified memory dependency adaptation**
- [x] **M3 — Production-grade GPU heap allocator**
- [x] **M4 — Actual memory-reclaiming mip eviction**
- [x] **M5 — Asynchronous texture streaming**
- [x] **M6 — RDNA2 texture decoding optimization**
- [x] **M7 — Advanced VRAM residency management**
- [x] **M8 — Native descriptor management**
- [x] **M9 — Persistent pipeline caching**
- [ ] **M10 — Command submission optimization**
- [ ] **M11 — Native resource correctness**
- [ ] **M12 — PC graphics settings infrastructure**
- [ ] **M13 — DLSS and upscaler infrastructure**
- [x] **M14 — Performance monitoring**
- [ ] **M15 — VIctory comparison framework — BLOCKED**
- [x] **M16 — Extended stress testing**
- [ ] **M17 — Memory footprint reduction**
- [x] **M18 — Integration readiness package for Codex**

## Verified status and evidence

### M1 — Comprehensive correctness audit — DONE (verified)

Audited the allocator, staging ring, fences, residency table and resource lifetime. Fixes, each with
a regression test, from `a4756b8` (merged into `native-memory` as `259cd8e`):

- destruction no longer shares the auto-reset fence event with a blocked submitting thread, and its
  wait gives up on device removal;
- a failed `CreatePlacedResource` returns its suballocated range instead of leaking it;
- chunks rounded to the 64 KiB placement alignment, oversized requests get a dedicated chunk;
- `HeapSuballocator::free` rejects double/overlapping/out-of-chunk/unmapped frees;
- chunk index overflow guarded; deferred-free list bounded and drained on release/statistics;
- reported local usage includes the persistent staging ring;
- mip-tail clamp no longer underflows for single-mip entries.

Code: `src/vram_manager.cpp`, `src/d3d12_device.cpp`, `include/project6/vram_manager.hpp`.
Tests: `rhi.heap_allocator` (portable hardening cases) and `rhi.warp.memory_manager`
(`tests/memory_manager.cpp`). Verified with a clean `/W4 /WX /EHsc /GR` Release build and
`ctest -C Release`.

### M2 — Unified memory dependency adaptation — DONE (verified)

The XMem/UMA layer (`xmem_*` in `ScarlettRhiBridge`) is served by the same native page table,
bounded staging ring, `HeapSuballocator` and `ResidencyController` — no second allocator, no CPU
shadow copy of GPU-local memory:

- G1 `xmem_map_physical_pages_scatter` tiles committed 64 KiB runs with bounds/overlap rejection;
- G2 devkit tools memory is an explicitly configured working set, reported unavailable by default,
  moving at most the verified 16 MiB block through the ring;
- G3 `xmem_alloc`/`xmem_free` plus null-base `xmem_virtual_alloc` carve the configured guest arena
  with full rollback on failure;
- guest writes are sliced through the staging ring on the dedicated COPY queue; page locks pin pools
  through `MakeResident`; budget pressure uses `trim_vram_to_budget`.

Code: `include/project6/scarlett_rhi_adapter.hpp`, `src/scarlett_rhi_adapter.cpp`.
Tests: `p6_scarlett_abi_test` (scatter round-trip and rejections, deterministic unavailable tools
path, capped staged transfer, aligned CRT alloc/free with arena reuse and double-free rejection).
Recorded on RTX 3050 Laptop with `--hardware --validate`.

### M3 — Production-grade GPU heap allocator — DONE (verified)

`8c4a8bd`: size-class chunk ladder derived from `heap_chunk_bytes`, dedicated chunks for oversized
or over-aligned requests, address-ordered best fit with coalescing, empty-chunk reclamation behind a
two-queue quiescence proof (the last submitted sequence of both queues when the chunk emptied), and
per-class/reclaimed/pending statistics.

Code: `include/project6/vram_manager.hpp`, `src/vram_manager.cpp`, `src/d3d12_device.cpp`.
Tests: `rhi.heap_allocator` (exact size-class placement, per-class accounting, quiescence matrix,
hardening) and `rhi.warp.memory_manager` (device-level 32 MiB in-flight upload withholds a chunk,
`wait_idle` releases it, accounting identity holds). `ctest -C Release`: 16/16 on WARP; hardware
`--validate` passed.

### M4 — Actual memory-reclaiming mip eviction — DONE (verified)

`create_streaming_texture2d(w, h, format, resident_mips[, mip_levels])` splits the chain into a
high-resolution placed resource (mips `[0, resident_mips)`) and a small always-resident tail
resource (the remaining mips). `evict_texture_mips` drains both queues, destroys the
high-resolution resource and returns its block to the suballocator — the bytes leave
`heap_allocated_bytes` — while the tail stays sampleable, so a blit at an evicted mip clamps to the
first resident mip instead of dereferencing freed memory. `promote_texture_mips` reallocates the
resource with undefined contents for the caller to re-upload (the streaming contract), and
`set_texture_first_resident_mip` performs a real eviction for a streaming texture.

Stats: `mip_streaming_texture_count`, `mip_evicted_texture_count`, `mip_reclaimed_bytes`,
`mip_promotion_count`, `mip_clamped_blit_count`. Reads/uploads/copies/barriers of an evicted mip
raise `std::logic_error` rather than touching a released resource.

Test `test_mip_eviction_reclaims_memory` (inside `rhi.warp.memory_manager`): 9-mip texture with a
3-mip head; byte-exact head and tail reads; eviction issued with a COPY upload still in flight
reclaims exactly `high_mip_bytes()`, the identity holds, tail reads survive, evicted-mip reads
throw; clamped blit samples the tail; promotion restores the head and re-upload is byte-exact;
residency-API demotion to mip 5 evicts and clamps to mip 5.

Code: `include/project6/rhi.hpp`, `src/d3d12_device.cpp`, `tests/memory_manager.cpp`.
Verified: clean `/W4 /WX /EHsc /GR` build, `ctest -C Release` 16/16 on WARP, and on RTX 3050 Laptop
under the shared GPU lease `rhi_memory_manager_test --hardware --validate`,
`rhi_correctness_test --hardware --validate` and `p6_scarlett_abi_test --hardware --validate` all
passed.

Still open (next milestones): budget trimming does not yet evict mips automatically (M7), and
promotion does not re-supply contents itself (streaming belongs to M5).

### M5 — Asynchronous texture streaming — DONE (verified)

`stream_texture_mips(texture, span<TextureMipUpload>)` submits a batch of tightly packed mips on the
dedicated COPY queue. An evicted streaming texture is promoted first, each payload is copied into the
staging ring before the call returns (so the caller's buffer need not outlive it), and the call
returns the COPY-queue fence covering the batch. `wait_copy_fence` observes that fence without
draining the direct queue; blits and readbacks that touch the texture already wait on it through the
per-texture copy dependency. `MemoryStats` reports `streamed_mip_count` and `streamed_bytes`.

Test `test_async_texture_streaming` (inside `rhi.warp.memory_manager`): evict, stream mips 0–2 in one
batch (promotion counted), wait on the COPY fence only and read the bytes back, a blit immediately
after a second batch samples the new payload (proving the cross-queue dependency), the tail is
undisturbed, an empty batch submits nothing, and mis-sized or out-of-range mips are rejected before
submission.

Code: `include/project6/rhi.hpp`, `src/d3d12_device.cpp`, `tests/memory_manager.cpp`.
Verified: clean `/W4 /WX /EHsc /GR` build, `ctest -C Release` 16/16 on WARP; on the RTX 3050 Laptop
under the shared GPU lease `rhi_memory_manager_test`, `rhi_transfer_test` and `p6_scarlett_abi_test`
all passed with `--hardware --validate`.

### M6 — RDNA2 texture decoding optimization — DONE (measured)

`PlaneLayoutResult::detile`/`tile` used to call `element_offset()` per texel: a block-index divide
plus two `scatter_bits` loops plus a runtime-size `memcpy` per element. Now:

- linear layouts copy one row per `memcpy`;
- tiled layouts precompute the separable x scatter once per mip (`x_intra[block_width]`), the y
  scatter once per row, and keep the block column incremental, so no division or scatter loop runs
  per texel;
- element copies dispatch on 1/2/4/8/16 bytes so the size is a compile-time constant and `memcpy`
  inlines;
- mip tails keep the generic per-element path, because their coordinates carry a per-mip offset.

Measured on this machine with `p6_xbox_texture_layout_test --bench` (120 passes over a 4 MiB mip 0,
MSVC Release `/W4 /WX`, three runs):

| layout | per-texel reference | block/row path | speedup |
| --- | --- | --- | --- |
| BC1 2048x2048 64KB_S | 282–287 MiB/s | 4.4–4.7 GiB/s | 15.7–16.6x |
| RGBA8 1024x1024 4KB_S | 308–315 MiB/s | 2.1–2.2 GiB/s | 6.9x |
| BC3 1280x720 4KB_D | 1.33–1.51 GiB/s | 6.2–6.9 GiB/s | 4.1–4.7x |

Correctness: the 21 addrlib FNV vectors, the truncation and dual-plane tests still pass, and the new
`test_block_table_equivalence` compares the optimized path byte-for-byte against a reference loop
that uses `element_offset()` per element for BC1/BC3/RGBA8 2D and a thick 3D layout, including
retile round trips. `ctest -C Release` is 16/16 and `p6_scarlett_abi_test --hardware --validate`
passed (it consumes the same detile path). The speedup is relative to this repository's previous
algorithm on this CPU; it is not a claim about any reference workload.

### M7 — Advanced VRAM residency management — DONE (verified)

`trim_vram_to_budget` now evicts at mip granularity before falling back to the residency
controller's whole-heap trim. Live streaming textures are tracked in the device; candidates are
unpinned textures with a resident high-resolution resource, ordered by the residency table's
last-used frame, and evicted until live usage (suballocator allocations + staging ring + resident
standalone resources) is at or below 85% of the effective budget. Capacity is deliberately not the
metric: releasing a high-resolution block lowers live usage immediately even while its chunk stays
reserved, which is also why a whole-heap trim is the fallback rather than the first move.

Test `test_budget_driven_mip_eviction`: three streaming textures with deterministic LRU order, the
middle one pinned. A budget equal to current live usage evicts exactly one high-resolution resource
(the oldest), reports the reclaimed bytes, leaves the pinned and recently used textures intact,
keeps the heap identity exact, samples the evicted texture from its tail, keeps the pinned texture
sampling its high-resolution mip, and then restores the demoted texture through promotion plus a
streaming batch.

Code: `include/project6/rhi.hpp`, `src/d3d12_device.cpp`, `tests/memory_manager.cpp`.
Verified: clean `/W4 /WX /EHsc /GR` build; `ctest -C Release` 16/16 on WARP; under the shared GPU
lease `rhi_memory_manager_test --hardware --validate` and `p6_scarlett_abi_test --hardware
--validate` passed on the RTX 3050 Laptop.

Still open: the policy has no visibility input (it uses LRU only), so a texture that is on screen
but untouched since a previous frame is as cold as any other until the caller touches it; and the
streamer that decides which mips to bring back is still the caller's.

### M8 — Native descriptor management — DONE (verified)

Descriptors now come from native descriptor memory the backend owns: `detail::DescriptorPool` is one
CPU-visible CBV/SRV/UAV heap (a copy source for the shader-visible blit table) whose slots are
handed out by the portable
`project6::rhi::DescriptorAllocator`. Allocation is first-fit over a sorted free list, so a released
range is reused at the lowest free index deterministically; adjacent ranges coalesce; each release
bumps its slot generation and is only recyclable after `retire(completed_fence)` observes the fence
it was released with, so a descriptor a pending draw still reads is never overwritten, and a stale
lease fails `is_live` instead of corrupting a live binding.

Textures own their SRV lease and a version `(epoch, mip, format, resource)`. `blit`/`present` ask
`State::source_srv` for the descriptor, which rewrites the view only when that version changes and
returns the cached one otherwise. Eviction and promotion bump the texture's descriptor epoch, so a
blit of an evicted texture rebinds the same slot to the resident tail resource (no leak, no stale
handle), and a promoted texture rebinds to the newly allocated high-resolution resource. Streaming
new mip contents into the same resource does not invalidate the binding. The per-draw blit ring is
unchanged apart from borrowing that SRV, so the existing fence-gated command slots still protect the
table until the draw completes. `MemoryStats` exposes pool capacity/live/peak and update/reuse/
release counters.

Tests: new portable `rhi.descriptor_allocator` (first-fit reuse, deterministic lowest-index reuse,
generation staleness, adjacent-range coalescing, fence-gated recycle, bounds) and
`test_descriptor_pool_rebinding` in `rhi.warp.memory_manager` (one descriptor per texture, repeated
blits reuse without rewriting, evict rebinds without allocating, promote rewrites once, stream keeps
the binding, and destruction returns every descriptor).

Code: `include/project6/descriptor_allocator.hpp`, `src/descriptor_allocator.cpp`,
`src/d3d12_descriptor_pool.{hpp,cpp}`, `src/d3d12_device.cpp`, `include/project6/rhi.hpp`,
`tests/descriptor_allocator.cpp`, `tests/memory_manager.cpp`.
Verified: clean `/W4 /WX /EHsc /GR` Release build; `ctest -C Release` **17/17** on WARP; under the
shared GPU lease `rhi_memory_manager_test --hardware --validate` passed, `rhi_memory_manager_test
--hardware --validate --soak 10` completed 2,474 streaming cycles with GPU validation, and
`rhi_correctness_test --hardware` and `rhi_blit_stress --hardware 3 4` passed on the RTX 3050 Laptop.

Still open: the pool is sized statically (256 descriptors) and grows no further; exhaustion drains
the queue and then reports a clear error instead of allocating another heap. There is no public
caller-facing descriptor API yet — only the backend's own SRV path uses the pool.

### M9 — Persistent pipeline caching — DONE (verified)

Every PSO this backend creates is the blit pipeline in `BlitPipeline::create_pipeline`, and that is
now the cache entry point. The pipeline's identity is a versioned key over the serialized root
signature, the compiled vertex and pixel bytecode, the render-target format and sample count, the
adapter vendor/device/subsystem ids and the pipeline name (`compute_pipeline_cache_key`). The
serialized `ID3D12PipelineLibrary` is wrapped in an envelope carrying a magic, `kPipelineCacheFormatVersion`,
the key, payload length and an FNV-1a checksum.

`DeviceOptions::pipeline_cache_path` (empty resolves to `%LOCALAPPDATA%\Project6\pipeline-cache\blit.pso`)
is read when the pipeline is prepared. The envelope is decoded and validated *before* any library is
created from it; only then does `LoadGraphicsPipeline` supply the PSO. A missing, empty, corrupt,
version-mismatched or key-mismatched blob never reaches the library: the device compiles fresh,
stores the PSO in a fresh library and atomically replaces the file (temporary file + rename), so a
rejected blob cannot leave a half-initialized device.
`export_blit_pipeline_cache()` returns the same envelope, and the in-memory `Device(adapter, blob)`
constructor validates it identically. An explicitly supplied blob is authoritative: if it is
rejected the device rebuilds instead of silently loading unrelated on-disk state.
`Device::pipeline_cache_stats()` reports the status, key, hits, misses, rebuilds, library bytes,
whether the file was written and the resolved path.

Tests: `rhi.pipeline_cache` proves key determinism and sensitivity to every key input, envelope
round-trip, version mismatch, wrong magic, truncation, checksum damage, key mismatch, missing and
empty files, atomic store/overwrite and deterministic default paths. `rhi.warp.correctness` adds a
five-device sequence on a temp path: fresh compile and export (status Missing, 1 miss), device
recreate with a disk load (status Loaded, 1 hit) rendering byte-identical output, a corrupt file
(1 rebuild), a truncated file (1 rebuild), and the repaired file hitting again; each device checks
GPU validation.

Code: `include/project6/pipeline_cache.hpp`, `src/pipeline_cache.cpp`, `src/d3d12_device.cpp`,
`include/project6/rhi.hpp`, `tests/pipeline_cache.cpp`, `tests/correctness.cpp`, `CMakeLists.txt`.
Verified: from-scratch configure + Release build with `/W4 /WX /EHsc /GR` (zero warnings);
`ctest -C Release` **18/18** on WARP (adds `rhi.pipeline_cache`); `rhi_correctness_test --warp
--validate` passed; under the shared GPU lease `rhi_correctness_test --hardware --validate` passed
(including the cache recreate path), `rhi_memory_manager_test --hardware --validate --soak 10` ran
2,543 streaming cycles, and `rhi_blit_stress --hardware 3 4` verified all 16,588,800 readback bytes
on the RTX 3050 Laptop.

This validation pass also caught a real M8 defect: the descriptor pool was created shader-visible,
and D3D12 rejects reading a shader-visible heap as a descriptor-copy source (debug layer 654). The
pool is now CPU-visible, which is what its copy-source role requires; `rhi_correctness_test --warp
--validate` and `--hardware --validate` both pass with the corrected pool.

Still open: the blit pipeline is the only PSO this backend owns, so the cache surface is that one
pipeline (the compute test creates its own PSO without a cache API). The cache is consulted when the
pipeline is prepared, i.e. on the first blit or export, not eagerly at device construction. Two
processes writing the same path race on the replace: the envelope validation guarantees one valid
file, but libraries are not merged.

### M11 — Native resource correctness — PARTIAL (verified slice)

Landed and regression-tested in this pass:

- `stream_texture_mips` preflights the whole batch before any side effect. A mis-sized, out-of-range,
  duplicate or valid-then-invalid batch raises without promoting an evicted resource, submitting a
  COPY command list, changing `streamed_mip_count`/`streamed_bytes` or touching the heap. A
  tail-only batch on an evicted texture copies into the always-resident tail and does not promote;
  a head batch promotes exactly once and submits once for all its mips.
- Mip content validity is explicit (`mip_valid`, cleared on eviction and promotion, set by upload and
  stream). A blit of a streaming texture never samples a mip whose contents were never provided: it
  advances to the next mip with content and counts the clamp.
- `DescriptorAllocator::is_live` now checks the exact allocation extent (start index and count per
  slot), so interior, shorter and longer leases with a valid generation are rejected and cannot free
  part of a live range. Test `test_exact_extent_leases`.
- The descriptor pool is paged: 256-entry CPU-visible pages created on demand up to 16 pages, with
  per-page first-fit allocation and recycling. `test_descriptor_pool_paging` holds 300 live sampled
  textures (two pages), releases half, drains and refills to 300 with no extra pages and proven slot
  reuse (`descriptor_pool_reuses`), still rendering byte-exact output.

Code: `src/d3d12_device.cpp`, `src/d3d12_descriptor_pool.{hpp,cpp}`,
`include/project6/descriptor_allocator.hpp`, `src/descriptor_allocator.cpp`, `include/project6/rhi.hpp`,
`tests/descriptor_allocator.cpp`, `tests/memory_manager.cpp`.
Verified: clean `/W4 /WX /EHsc /GR` build, `ctest -C Release` 18/18 on WARP,
`rhi_correctness_test --warp --validate`; under the shared GPU lease
`rhi_memory_manager_test --hardware --validate --soak 10` (2,309 validated cycles),
`rhi_correctness_test --hardware --validate` and `rhi_blit_stress --hardware 3 4` passed.

Still open in M11: cross-queue subresource state matrix, stale handles after device recreation, odd
and block-compressed edge mips, legal typeless views, placed RT/DS initialization, XMem
scatter rollback under injected allocation failure, and the Scarlett bridge concurrency boundary.

### M10 — Command submission optimization — PARTIAL (verified slice)

`stream_texture_mips` now records every validated mip copy into one staging slice, one COPY command
list and one fence (`submit_async_copy_batch`), and reuses the existing COPY slot/backpressure path.
Transition barriers for the batch are submitted once before it. Test `test_streaming_preflight`
asserts that a two-mip head batch and a one-mip tail-only batch each add exactly one
`copy_queue_submissions`, against one submission per mip in the previous implementation (a three-mip
batch therefore drops from three submissions to one on the same workload). Upload order, per-mip
fences and the returned fence are unchanged.

Still open in M10: measure CPU submission time and allocator waits with M14 counters, remove the
global drains in `evict_streaming_head` and budget trimming in favour of targeted last-use fences,
bounded backpressure/peak temporary allocation for large batches, and device-loss follow-through.

### M14 — Performance monitoring — DONE (verified)

`Device::performance_snapshot()` reports deltas since the previous call: frame index and frames since
the previous snapshot, wall-clock interval and the implied frame rate from `advance_frame`, COPY
submissions, uploaded bytes (payload plus staging padding, counted where the submission is recorded),
streamed bytes, evictions and promotions, plus the current heap allocation, local usage and budget.
The first call establishes a baseline and returns zeros; `reset_performance_baseline()` does the
same on demand. It is CPU-side instrumentation only — GPU intervals stay with
`enable_blit_gpu_timing`/`take_blit_gpu_timing`, so nothing here claims GPU timing.

Test `test_performance_monitoring`: baseline zeros, a staged upload visible as a COPY submission and
uploaded bytes, no frame rate without `advance_frame`, two advances producing a frame delta, a
positive interval and frame rate, a clean reset, and continued counting afterwards.

Code: `include/project6/rhi.hpp`, `src/d3d12_device.cpp`, `tests/memory_manager.cpp`.
Verified: clean `/W4 /WX /EHsc /GR` build, `ctest -C Release` 16/16 on WARP,
`rhi_memory_manager_test --hardware --validate` passed on the RTX 3050 Laptop.

Not done here: no exported log/JSON format (M15 would consume one), and no per-draw CPU timings.

### M15 — VIctory comparison framework — BLOCKED

Blocked on absent input, not on code. A comparison framework needs a reference workload from the
same title route: recorded frame times, memory samples and transfer traces with build settings,
internal render scale, mip settings and fixed landmarks. This repository contains only the filtered
`docs/evidence/victory-reference.log` excerpt (copy shapes and float readback sizes) — the full
VIctory logs live under `D:\gta 6`, outside the worktree and outside this mission's permitted scope,
and `HANDOFF_MEMORY.md` already records that no VIctory memory/transfer baseline exists here.

Building the harness without a matched route would produce numbers nothing can be compared against,
which is exactly what this mission forbids. Unblock requires the authorised reference run and its
logs; the memory side already exposes what such a comparison would consume (`MemoryStats`,
`PerformanceSnapshot`, `BlitGpuTiming`, `--xmem-throughput`).

### M16 — Extended stress testing — DONE (verified)

`rhi_memory_manager_test --soak <seconds>` repeats the full streaming lifecycle: create a 9-mip
streaming texture, stage uploads, blit and read back, evict the high-resolution resource, sample the
clamped tail, promote, stream a batch with new contents, blit and read back again, destroy it, and
periodically retire chunks and advance frames. Every cycle asserts the samples, the heap accounting
identity, the live streaming count and the reclaimed-byte counter; shutdown re-checks the identity.
Any leak, stale quiescence proof or lost tail fails the run instead of showing up as slow drift.

Observed: WARP 4,780 cycles in 5 s; RTX 3050 Laptop `--hardware --validate --soak 30` 6,824 cycles
in 30 s, exit 0, so GPU-based validation recorded no errors. Reclaimed bytes and promotions match the
cycle count in both runs. This is a bounded soak, not a multi-hour burn-in: the mode takes any
duration up to 3600 s so a longer run is a flag, not new code.

### M18 — Integration readiness package for Codex — DONE

`docs/INTEGRATION_READINESS.md` is the handoff package: the stable call surface with its guarantees,
the invariants a caller can assert (accounting identity, quiescence proof, evicted-mip behaviour,
staging lifetime, external serialization), reproducible verification commands including the shared
GPU lease, recorded results, and an explicit list of what is not shipped (M8–M13, M15, M17). It adds
no requirement on the bridge's existing resource-ID, address or fence APIs, and does not touch
Codex's worktree.

## Session log on `native-memory`

| commit | milestone | verification |
| --- | --- | --- |
| `c8b326c` | roadmap + M1–M3 re-verified | code symbols present, clean build, ctest 16/16 |
| `175e569` | M4 memory-reclaiming mip eviction | ctest 16/16, hardware memory manager + correctness + Scarlett `--validate` |
| `b786d6f` | M5 asynchronous mip streaming | ctest 16/16, hardware memory manager + transfer + Scarlett `--validate` |
| `9ccbe97` | M6 RDNA2 decode optimization | byte-equivalence test, 4.1–16.6x measured, ctest 16/16, hardware Scarlett |
| `4acbea7` | M7 budget-driven mip eviction | ctest 16/16, hardware memory manager + Scarlett `--validate` |
| `e6e6f72` | M14 performance snapshots; M15 blocked | ctest 16/16, hardware memory manager `--validate` |
| `a04b71e` | M16 bounded soak | 4,780 WARP cycles / 5 s, 6,824 hardware cycles / 30 s with validation |
| `5eaa9a2` | M8 native descriptor management | ctest 17/17, hardware memory manager `--validate`, 2,474 validated soak cycles / 10 s, correctness + blit stress |
| `f2a47b8` | M9 persistent pipeline cache + descriptor-pool visibility fix | ctest 18/18, WARP `--validate`, hardware correctness `--validate`, 2,543-cycle soak, blit stress |
| `9949e5c` | M10/M11 slice: streaming preflight, batched copies, exact-extent leases, paged descriptors | ctest 18/18, WARP `--validate`, 2,309-cycle hardware soak `--validate`, hardware correctness + blit stress |

**Next actionable milestone: finish the GitHub PR hand-off (branch is pushed and mergeable), then
M10/M11 remainder (targeted retirement instead of global drains; the resource-correctness matrix),
then M17 measurements.** M12, M13 and the M15 tooling are independent and can be interleaved; M15's
actual comparison stays blocked on reference data.

## Conventions

- Build directory `build-memory` (gitignored, never Codex's `build-strict`).
- `MSYS2_ARG_CONV_EXCL='*' cmake -S . -B build-memory -A x64 -DCMAKE_CXX_FLAGS="/W4 /WX /EHsc /GR"`.
- Every milestone pass ends with: build, `ctest -C Release`, hardware `--validate` through the GPU
  lease, docs updated, commit, push.

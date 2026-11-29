# Project 6 — Native PC Memory Architecture vs. Xbox Scarlett UMA

**Target Hardware Profile**
- **CPU**: Intel Core i7-13720H
- **GPU**: NVIDIA GeForce RTX 3050 Laptop GPU (`PCI\VEN_10DE&DEV_25A2&SUBSYS_13B61462`, 3962 MiB dedicated VRAM, discrete non-UMA, Wave32 native)
- **System RAM**: 16 GB DDR5
- **OS / Graphics API**: Windows 11 + Native Direct3D 12

> **Note on Adapter Display Name (`DXGI_ADAPTER_DESC1::Description`)**:  
> On this machine, Windows Registry `HKLM\SYSTEM\CurrentControlSet\Control\Class\{4d36e968-e325-11ce-bfc1-08002be10318}\0000` has `DriverDesc = "NVIDIA GeForce RTX 4090"` paired with `MatchingDeviceId = "pci\ven_10de&dev_25a2&subsys_13b61462"`. Project 6 therefore treats PCI `(vendor_id, device_id, subsystem_id)`, `DedicatedVideoMemory`, and `D3D12_FEATURE_DATA_ARCHITECTURE1` as authoritative rather than trusting DXGI string names.

---

## 1. Verified Xbox Scarlett UMA Inventory in `game_scarlett_master.exe`

Static PE `.text`/`.pdata`/IAT analysis of `game_scarlett_master.exe` (`TimeDateStamp = 0x6af783d4`, `ImageBase = 0x140000000`, `SizeOfImage = 0x0b06d000`) shows that **all** Xbox unified-memory (`xmem.dll`), virtual-memory configuration (`d3d12_xs.dll`), and console texture swizzle (`xg_xs.dll`) dependencies are concentrated into a small, enumerable set of engine sites:

| API / Import | Thunk VA | Call Sites | Functions Using It | Verified Behavior & Purpose | PC Native Disposition |
|---|---|---|---|---|---|
| `d3d12_xs.dll!D3D12ConfigureVirtualMemoryX` | `0x145F3FD60` | 1 | `0x141e1cf60..0x141e1d5ed` (`0x1e1cfe0`) | Sizes Xbox GPU/CPU page tables (`8 GiB` / `12 GiB` virtual range shifted `<< 33`, `4 KiB -> 2 MiB` PDE calc) | **REMOVE** (WDDM/D3D12 owns page tables) |
| `xmem.dll!XMemVirtualAlloc` | `0x145F3FCC0` | 23 | `0x14193de10` (1), `0x141d6e620` (2), `0x141e1cf60` (6), `0x141e6c110` (4), `0x141e86440` (6), `0x142216390` (1), `0x142478440` (1), `0x145ba6c10` (1), `0x145eb1fa0` (1) | Reserves huge UMA VA ranges (`0x1471BF970`/`0x1471BF978` `8/12 GiB`, `0x1471C13A8..0x1471C1428` 9 RAGE virtual heaps, `[0x149E1DAC0..0x149E1DAD0]` GPU physical VA base, `[0x1478CB800]` `20 MiB` pool, `[0x14ABCE1C0]`, texture VA `[0x14193de10]`) | **REPLACE AT RHI** (`DEFAULT` heaps for GPU, ordinary `VirtualAlloc`/C++ heaps for CPU metadata, D3D12 `UPLOAD` ring for streaming) |
| `xmem.dll!XMemAllocatePhysicalPages` | `0x145F3FCD0` | 4 | `0x141e6c110`, `0x141e86440`, `0x1422163d0`, `0x145eb2780` | Allocates 64 KiB physical pages (`size >> 16`) for GPU heap (`0x1475DF180`), descriptor/ring pools (`0x1475DF140..90`), title page pools (`0x1471B63B8`, `0x1475EAEE0`) | **REMOVE / REPLACE WITH D3D12 HEAPS** (`CreateHeap` / suballocated `DEFAULT` pools) |
| `xmem.dll!XMemMapPhysicalPages` | `0x145F3FCE0` | 12 | `0x141e6c110` (1), `0x141e86440` (5), `0x142216940` (1), `0x142473090` (4 tear-down unmaps), `0x142474660` (1) | Maps physical pages into reserved CPU+GPU UMA virtual addresses | **REMOVE / REPLACE** (no physical page remapping on discrete GPU) |
| `xmem.dll!XMemMapPhysicalPagesScatter` | `0x145F3FD20` | 2 | `0x140b18dc0`, `0x140f2c470` | Scatter-maps/unmaps `[0x1471BFF00]` & streamed resource pages onto `[0x149E1DAC0]/[0x149E1DAD0]` | **REPLACE AT RHI** (async copy queue upload / discrete VRAM suballocation + tiled detile on upload) |
| `xmem.dll!XMemFreePhysicalPages` | `0x145F3FD10` | 3 | `0x141e6c110`, `0x141e86440`, `0x142473090` | Releases 64 KiB physical pages on shutdown/free | **REMOVE / REPLACE** (`ID3D12Heap::Release` after fence completion) |
| `xmem.dll!XMemGetWorkingSetStatistics` | `0x145F3FCF0` | 3 | `0x142215fd0` (2), `0x142474500` (1) | Tools working-set query & crash-handler telemetry | **SHIM** (`IDXGIAdapter3::QueryVideoMemoryInfo` / `PROCESS_MEMORY_COUNTERS_EX`) |
| `xmem.dll!XMemIsToolsMemAvailable` | `0x145F3FD00` | 1 | `0x142215fd0` | Checks devkit extended tools RAM | **SHIM** (return `FALSE` in retail PC port) |
| `xmem.dll!XMemTransferMemory` | `0x145F3FD70` | 1 | `0x142215fd0` (`0x221608e`) | Transfers devkit/tools working-set block (`<= 16 MiB`) | **SHIM** (no-op when tools mem unavailable) |
| `xmem.dll!XMemAlloc` / `XMemFree` | `0x145F3FD90` / `0x145F3FDA0` | 3 / 2 | `0x141d6bdf0`, `0x142474500`, `0x145b52510` / `0x142474500`, `0x1443ae950` | Telemetry (`30 MiB` Anaconda / `10 MiB` Lockhart capture buffer) and allocator fallback | **SHIM** (`_aligned_malloc` / `HeapAlloc` or telemetry disable) |
| `xmem.dll!XMemAllocDefault` / `FreeDefault` | `0x145F3FD40` / `0x145F3FD50` | 0 / 0 direct `.text` E8 | IAT slots `0x6793a08`, `0x6793a20` | Exported/CRT hook slots only | **SHIM** (`malloc`/`free`) |
| `xg_xs.dll!XGCreateTextureComputer` | `0x145F3FF40` | 4 | `0x1403441f0`, `0x140979c40`, `0x1416f7100`, `0x145121980` | Computes Xbox RDNA2 `256B_S` / `64KB_S_X` layout, subresource offsets, and CPU-side swizzled `CopyIntoSubresource` | **REPLACE AT RHI** (`ID3D12Device::GetCopyableFootprints` + Project 6 `xbox_texture_layout` detiler on pre-tiled disk textures) |
| `xg_xs.dll!XGSuggestSwizzleMode` | `0x145F3FF50` | 2 | `0x140c4b030`, `0x144ecc940` | Suggests Scarlett micro-tile swizzle mode for `grcTexture` | **REMOVE / REPLACE** (`D3D12_TEXTURE_LAYOUT_UNKNOWN` native GPU swizzle) |

---

## 2. Classification of UMA Memory Contracts

Every CPU/GPU memory interaction in `sga` and `grc` maps cleanly onto one of three strategies—**never** recreating a shadow mirror of system RAM across all allocations:

1. **CPU-accessible GPU buffers (dynamic constants, transient vertex/index streams, upload buffers)**  
   - **Original behavior**: Title allocates UMA VA via `0x141e6c110` / `0x141e86440` or lock-maps `[+0x44] & 8` resources and writes directly via CPU pointers (`grcBuffer::cpu_va`).  
   - **PC RHI Strategy (*Narrow Compatibility + Streaming Ring*)**: Permanent static resources reside exclusively in GPU `D3D12_HEAP_TYPE_DEFAULT` heaps with **no permanent CPU mirror**. CPU writes go into a bounded, fence-reclaimed **`D3D12_HEAP_TYPE_UPLOAD` staging ring** (or transient ring allocation for dynamic constant/vertex draws) copied asynchronously via the dedicated **`D3D12_COMMAND_LIST_TYPE_COPY`** queue and synchronized to Direct/Compute with a lightweight GPU-to-GPU fence wait.

2. **Pre-tiled disk-streamed textures & mip tails (`[+0x44] & 0x10`)**  
   - **Original behavior**: Disk packages contain pre-swizzled RDNA2 data (`Display` / `64KB_S_X` / `Thin`), scatter-mapped (`0x140f2c470`) onto physical UMA pages so the Xbox GPU reads them in place.  
   - **PC RHI Strategy (*Replace at RHI*)**: Decode/detile each streamed mip once at upload time using `project6_xbox_texture_layout` into the bounded `UPLOAD` staging ring, upload via `CopyTextureRegion` on the Copy queue, and immediately recycle the staging slice. Under 4 GB VRAM budget pressure, drop highest-detail mip levels cleanly via `ID3D12Device::MakeResident`/`Evict` or mip-tail residency clamping (`MostDetailedMip`).

3. **Descriptor & Inline Constant Storage (`0x141e86440`, `0x14501f530`)**  
   - **Original behavior**: Allocates shader-visible descriptor rings and 32-byte Xbox hardware descriptors in write-combined UMA virtual memory, tempting emulators into per-draw 4 KB page hashing.  
   - **PC RHI Strategy (*Remove UMA Scanning*)**: Do not store or scan 32-byte Xbox descriptors. Translate RAGE root-table / `PRIV` descriptor slots directly to native D3D12 `ID3D12DescriptorHeap` handles + 64 KB-aligned `ConstantBufferRing`.

4. **Render Targets, Depth Stencil, & UAVs**  
   - **Original behavior**: Placed inside pooled UMA VA ranges (`0x149E1DAC0..0x149E1DAD0`).  
   - **PC RHI Strategy (*Replace with Suballocated DEFAULT `ID3D12Heap`*)**: Placed inside budget-tracked `D3D12_HEAP_TYPE_DEFAULT` heaps (`D3D12_HEAP_FLAG_ALLOW_ONLY_RT_DS_TEXTURES` / `ALLOW_ONLY_NON_RT_DS_TEXTURES` / `ALLOW_ONLY_BUFFERS` where Tier 1 heap separation applies, or unified Tier 2 heaps), with explicit D3D12 `ResourceBarrier` transitions driven by `0x4dbce00` state tracking.

5. **GPU-Generated Readbacks (`occlusion queries`, `frame capture`, `telemetry`)**  
   - **Original behavior**: CPU reads directly from UMA pointer after fence waits.  
   - **PC RHI Strategy (*Narrow Explicit Readback*)**: Only allocate `D3D12_HEAP_TYPE_READBACK` transiently or in small bounded ring slots for explicit `Device::readback(...)` / query resolution—never for regular textures or buffers.

---

## 3. Native PC VRAM Manager Design (RTX 3050 4 GB Budget)

To run smoothly inside a 3962 MiB DXGI local budget shared with Windows DWM and OS processes:
- **Dynamic DXGI Budget Polling**: Query `IDXGIAdapter3::QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, ...)` to observe live `Budget` and `CurrentUsage`, enforcing a conservative watermark (e.g., `85%` soft eviction threshold, `95%` hard ceiling) rather than hardcoding 4096 MiB.
- **Dedicated Async Copy Engine**: Use `D3D12_COMMAND_LIST_TYPE_COPY` + `copy_fence_` decoupled from `D3D12_COMMAND_LIST_TYPE_DIRECT`, emitting `direct_queue->Wait(copy_fence, value)` **only** when a resource with pending copy work is consumed on Graphics/Compute, eliminating idle pipeline stalls between unrelated uploads and rendering.
- **Bounded Reusable Staging Ring**: Pre-allocated persistent `D3D12_HEAP_TYPE_UPLOAD` ring buffer (zero per-upload `CreateCommittedResource` calls on streaming paths) with fence-tracked head/tail reclamation and overflow fallback only for oversized single-shot allocations.
- **Heap Suballocation & LRU Residency/Mip Eviction**: Group discrete resources inside medium-sized `ID3D12Heap` chunks (e.g., 16–32 MiB) so evicting idle assets (`ID3D12Device::Evict`) frees real WDDM memory under pressure and promotes them (`MakeResident`) before re-use, alongside dynamic mip-tail residency clamp metadata.
- **Thread-Safe Ownership & Ordered Fence Retirement**: All resource tables, CPU/GPU VA maps, staging ring cursors, and bounded LRU caches (`shader_cache_`, transfer log) are guarded by mutexes, and fence retirement **always** confirms GPU completion before destroying or recycling backing `ID3D12Resource` objects.
- **Placed Render-Target/Depth Initialization**: A `CreatePlacedResource` allocation inside a recycled `ID3D12Heap` chunk does not inherit the runtime zero-initialization that a committed resource gets, so D3D12 GPU-based validation rejects first use with error **1422** (`Placed resources ... with either render target or depth stencil flags must be initialized with a Discard/Clear/Copy operations before other operations are supported`). `Device` therefore discards every placed `RenderTarget`/`DepthStencil` texture at creation time (`COMMON -> RENDER_TARGET|DEPTH_WRITE -> DiscardResource -> COMMON`) instead of relying on committed-resource zero fill or on retaining a CPU shadow of the contents.
- **Destructor Retirement**: `Buffer`/`Texture2D` destruction waits on the recorded DIRECT and COPY fence values before releasing its `ID3D12Resource`, and re-makes an evicted allocation resident first, so a resource is never destroyed while a queue still references it and an evicted pageable is never released while unmapped.

### Milestone I verification (2026-11-29)

Clean fresh configure and Release build with `/W4 /WX /EHsc /GR`, then:

- `ctest -C Release`: **15/15 passed** on WARP, including `rhi.warp.memory_manager` (portable ring/suballocator/residency checks plus the device streaming, eviction, promotion and destruction cases).
- `--hardware --validate` on PCI `10de:25a2` (subsystem `13b61462`, LUID `0x12f4f`, 3962 MiB): transfer, texture replay, correctness, memory manager, Scarlett ABI adapter, and hidden presentation (`submitted=5, occluded=0`) all passed with zero D3D12 validation errors.
- `rhi_blit_stress --hardware 120 16 --gpu-timing`: 1,920 1080p blits in **243.565 ms** (`7882.900` blits/s, queue `p50=1.937 ms` / `p95=2.693 ms`, mean `105.305 us` per blit), all `16,588,800` readback bytes verified, DXGI local usage `46,039,040 B` against a `3,531,289,396 B` budget. The Milestone H committed baseline for the same workload was `283.637 ms` / `6769.228` blits/s / `114.048 us`; usage grew by the fixed 16 MiB staging ring plus one lazily reserved heap chunk per `HeapKind`.

---

## 4. XMem-Layer Adaptation in `ScarlettRhiBridge` (implemented)

At Milestone I the bridge had no `xmem.dll` surface at all — the RAGE unified-memory entry points were
absent, not stubbed. `ScarlettRhiBridge` now exposes a typed XMem layer (`xmem_*`) that binds each
verified `xmem.dll` entry point to the memory manager above:

| Bridge operation | Adapts | Native backing |
| --- | --- | --- |
| `xmem_virtual_alloc` / `xmem_virtual_free` | `XMemVirtualAlloc` / `XMemVirtualFree` | Guest-VA reservation bookkeeping on 4 KiB pages with overlap and alignment rejection. Reserve-only means no host memory is committed, which matches the guest contract. |
| `xmem_allocate_physical_pages` / `xmem_free_physical_pages` | `XMemAllocatePhysicalPages` / `XMemFreePhysicalPages` | Real 64 KiB physical pages: a device buffer placed through `HeapSuballocator` chunks, zero-filled through the staging ring, released by the retirable-fence buffer destructor. |
| `xmem_map_physical_pages` / `xmem_unmap_physical_pages` | `XMemMapPhysicalPages` / `XMemUnmapPhysicalPages` | Page-granular (64 KiB) mapping table from guest VA ranges into committed pool offsets, validated against reservations and pool bounds. |
| `xmem_map_physical_pages_scatter` | `XMemMapPhysicalPagesScatter` | One page-table entry per committed 64 KiB run, tiled into one reserved range using the same table as single-range mapping; pool bounds, reservation containment and overlap are all validated before any mutation, so a rejected scatter leaves the mapping state untouched. |
| `xmem_tools_memory_available` / `xmem_tools_working_set_bytes` / `xmem_fill_tools_memory` / `xmem_transfer_tools_memory` | `XMemIsToolsMemAvailable` / `XMemTransferMemory` | Devkit tools RAM as an explicitly configured host buffer. The retail default (0 bytes) reports unavailable and rejects both the tool-side write and any transfer; a configured set moves at most the verified 16 MiB block through the same bounded staging ring and page table. |
| `xmem_alloc` / `xmem_free` | `XMemAlloc` / `XMemFree` | CRT-style aligned allocation from the configured guest arena: a committed reservation for the 64 KiB-rounded range, a placed page pool, and a page-table mapping, each rolled back on failure. Freed ranges return to the arena and are reused exactly. |
| `xmem_write_mapped` / `xmem_read_mapped` | CPU writes and reads behind the UMA pointer | Writes slice into the bounded `UPLOAD` staging ring and submit on the dedicated COPY queue with `Queue::Wait` fences; reads use the READBACK path that already waits on the resource's pending copy fence. |
| `xmem_lock_pages` / `xmem_unlock_pages` | Page-lock helpers used around GPU submission | `MakeResident` promotion plus residency pinning (`Device::set_buffer_pinned`) so `trim_vram_to_budget` cannot evict a locked pool's heap chunk. |
| `xmem_flush_pages` | CPU-write flush before GPU use | Queue drain (`Device::wait_idle`). D3D12 exposes no scoped flush for a persistent upload ring, so the flush is device-wide and reports the flushed range. |
| `xmem_working_set_statistics` | `XMemGetWorkingSetStatistics` | Live DXGI budget/usage plus ring, heap, residency, eviction, promotion, staging and page counters, in bytes and 64 KiB pages. |
| `xmem_trim_to_budget` | 4 GB VRAM pressure policy | `Device::trim_vram_to_budget` (85% target fill, DXGI `Budget`/`CurrentUsage`, `ID3D12Device::Evict`). |

No CPU shadow of GPU memory is created: the only CPU-writable copy is the shared staging ring, and
each mapped guest range is a window into a placed device buffer.

### Measured numbers (this host, 2026-11-29)

- Adapted-path correctness run (`p6_scarlett_abi_test --warp`, CTest `rhi.warp.scarlett_abi_adapter`):
  24 guest pages reserved (1.5 MiB), 18 physical pages committed (1.125 MiB) across 2 pools in 2
  one-MiB heap chunks, 39 pages (2.4375 MiB) staged through a 256 KiB ring with **0 committed
  staging fallbacks**, a cold 16-page (1 MiB) pool evicted under a 1 MiB budget target while the
  locked 2-page pool stayed resident, then promoted back byte-exact, and both suballocated heap
  blocks returned exactly on free.
- `--xmem-throughput` (16 MiB mapped range, 16 MiB ring, writes plus flush):
  - NVIDIA RTX 3050 Laptop (PCI `10de:25a2`), `--hardware --validate`: **1.690 ms, 9,468.02 MiB/s**,
    0 fallbacks, `staged_bytes=33,554,432` (16 MiB zero-fill plus 16 MiB writes), reported budget
    `3,531,289,396` bytes.
  - WARP: **7.804 ms, 2,050.23 MiB/s**, 0 fallbacks, budget `7,743,142,605` bytes.

### VIctory comparison status

The only VIctory reference artifact in this repository is
[`docs/evidence/victory-reference.log`](evidence/victory-reference.log), which records copy geometry
(format, extent, source pitch) and streaming/present events. It contains **no memory-usage or
transfer-rate counters**, so no VIctory memory/transfer baseline can be computed here and none is
claimed. The numbers above are Project 6 self-measurements.

### G1–G3 status

`XMemMapPhysicalPagesScatter` (G1), devkit tools memory (G2) and the CRT-style `XMemAlloc`/
`XMemFree` fallback with a null-base `XMemVirtualAlloc` (G3) now run through that same page table,
staging ring, suballocator and residency controller. No second allocator, staging ring or shadow
copy was introduced, and the page granularity and alignment contracts are unchanged.

The two guest-only paths remain opt-in because a retail PC has neither a devkit tools partition nor
a guest address space: tools memory requires `xmem_tools_working_set_bytes` and CRT allocations
require `xmem_arena_base`/`xmem_arena_span`. Unconfigured calls raise explicit `std::logic_error`s
instead of fabricating addresses, zeroed statistics or fake success. See
[RAGE_NON_RHI_DEPENDENCIES.md](RAGE_NON_RHI_DEPENDENCIES.md) §2.

---

## 5. Native memory contracts and the interfaces Codex should use (Milestone 1/2)

The bridge and the device now classify every engine allocation before it reaches D3D12. The
classification is deliberately small, and each entry is backed by exactly one mechanism:

| Contract | Engine requirement | Interface | Backing |
| --- | --- | --- | --- |
| `MemoryContract::CpuOwned` | The engine dereferences the pointer directly; the GPU never reads it (CRT pools, engine metadata, devkit tools working set). | `project6::memory::CpuOwnedMemory` | One `VirtualAlloc` reservation with a committed window on the requested alignment (page granularity, 64 KiB default, arbitrary power-of-two up to the reservation), optional trailing `PAGE_GUARD` page. Real host addresses only; no GPU virtual address is invented. |
| `MemoryContract::GpuLocal` | GPU-only storage: render targets, depth, sampled textures, vertex/index/constant data that is uploaded rather than written in place. | `Device::create_buffer`, `Device::create_texture2d`, `Device::create_rgba8_texture` | `D3D12_HEAP_TYPE_DEFAULT`, placed in budget-tracked 64 KiB-aligned heap chunks through the single `HeapSuballocator`. |
| `MemoryContract::Upload` | Transient CPU-to-GPU bytes with a known size and lifetime. | `Device::upload`, `Device::enqueue_upload` | The one bounded persistent `UPLOAD` staging ring on the dedicated COPY queue; oversized single transfers fall back to one committed upload buffer and are counted in `MemoryStats::staging_fallback_allocations`. |
| `MemoryContract::Readback` | GPU-to-CPU bytes that are only valid after an explicit wait. | `Device::readback`, `Device::wait_fence`, `Device::wait_idle` | Transient `READBACK` heap buffers, or a persistent `create_mapped_readback_buffer` mapping read in place after a drain. |
| `MemoryContract::PersistentMapped` | A bounded GPU-visible buffer the engine rewrites across frames. | `Device::create_mapped_upload_buffer` -> `MappedBuffer` | One committed `UPLOAD` heap resource with one persistent map. `mark_dirty`/`flush` record which bytes changed; nothing is copied and no GPU-local shadow exists. |

There is intentionally **no** contract for a permanent CPU mirror of GPU-local memory. Nothing
verified in the title requires one, and providing it would double VRAM use on a 4 GB budget.

### Rules for the runtime integration module

1. **Guest CPU pointers must point at host pages.** A `GuestCpuAddress` handed back to the engine may
   only be derived from `CpuOwnedMemory::data()`, or from the guest VA arena whose bytes are committed
   through the suballocator (`xmem_*` in `ScarlettRhiBridge`). Never return a D3D12 resource GPU
   virtual address as a CPU pointer.
2. **Never write through a `DEFAULT` resource.** Dynamic constants, transient vertex/index data and
   streamed texture payloads go through `upload`/`enqueue_upload` or a `MappedBuffer`.
3. **Order writes before submissions.** For `MappedBuffer`: write through `data()`, call `mark_dirty`
   for the written range, `flush()` (which observes and clears the ranges and returns a new
   generation), then submit the queue work that reads it. The GPU sees upload-heap bytes directly;
   the flush is bookkeeping, not a copy, so the submission is what makes the ordering true.
4. **Read only after a fence.** `MappedBuffer` readback mappings and `Device::readback` are valid only
   after `wait_fence(value)`/`wait_idle()` observed the producing copy. `readback(MappedBuffer)`
   performs that wait for you.
5. **Keep mapped lifetime explicit.** `MappedBuffer` is move-only and unmaps in its destructor. Do not
   cache a `data()` pointer past the object's lifetime, and do not keep a persistent mapping for a
   one-shot upload when the ring already has a slice.
6. **Threading.** `Device` entry points and resource state fields are not internally locked against
   concurrent callers; `ScarlettRhiBridge` serializes its own use under one mutex. The atomics in
   `MemoryStats` are the only concurrently readable device state.
7. **Budget and heap capacity.** Call `trim_vram_to_budget` (or `xmem_trim_to_budget`) on the same
   thread that submits work. Pinned resources (`set_texture_pinned`/`set_buffer_pinned`,
   `xmem_lock_pages`) stay resident. Heap capacity follows a size-class ladder derived from
   `DeviceOptions::heap_chunk_bytes` (§6), so a small resource reserves a small chunk and a request
   larger than the largest class gets a dedicated chunk; `heap_chunk_bytes` no longer means "every
   chunk is this big". An empty chunk is returned to the driver only after both queues complete past
   the moment it emptied, so a heap does **not** shrink the instant a resource dies: call
   `reclaim_empty_heap_chunks()` after a drain when VRAM must actually be released, read
   `heap_reclaimed_bytes`/`heap_pending_reclaim_chunk_count` instead of assuming immediate shrinkage,
   and do not keep a `Texture2D`/`Buffer` alive past the point where its chunk should be recoverable.

### Correctness fixes landed with these interfaces (Milestone 1)

Confirmed and fixed in this branch:

- **Fence-event sharing across the destruction path.** A resource destructor waited on the same
  auto-reset `HANDLE` that a submitting thread was blocked on, so one signal woke only one waiter and
  the other could block forever. Retirement now uses dedicated events and a bounded wait that gives up
  when the device is removed.
- **Partial allocation failure leaked heap space.** `CreatePlacedResource` failing after a successful
  suballocation left the range marked live forever. The range is now returned before the error
  propagates.
- **Heap chunk geometry.** Chunk size is rounded to `D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT`
  (64 KiB) instead of passing a user-specified, possibly unaligned `heap_chunk_bytes` straight to
  `CreateHeap`, and an allocation larger than the default chunk now gets a dedicated chunk sized to it
  instead of escaping the pool.
- **Double free / overlapping free corrupted the free list.** `HeapSuballocator::free` now rejects a
  bogus chunk index, a range outside its chunk, accounting that does not cover the block, and a range
  that overlaps an already-free range. Previously a double free inserted a duplicate range and the
  next two allocations could receive the same bytes.
- **Chunk index overflow.** `add_chunk` throws instead of wrapping the 32-bit `heap_index`.
- **Unbounded deferred-free list.** Completed deferred heap frees are reclaimed on release and when
  statistics are read, not only on the next allocation.
- **Budget under-reporting.** `MemoryStats::local_usage_bytes` now covers the persistent staging ring,
  so a device whose DXGI counters have not caught up cannot report less local memory than it holds.
- **Mip-tail clamp underflow.** `set_first_resident_mip` no longer wraps `mip_levels - 1` for
  single-subresource entries.

Audited and found already correct, so unchanged: copy-queue to direct-queue fence ordering
(`Queue::Wait` on the exact copy value, only when the consuming resource needs it), copy-slot and
descriptor-slot resource retention, the bounded shader LRU and transfer log, placed RT/DS
initialization before first use, and the XMem G3 arena rollback. No performance claim is made here:
the allocator change is a placement policy, and this branch records no new timing measurements.

## 6. GPU heap allocator: size classes and empty-chunk reclamation (Milestone 3)

`HeapSuballocator` is an address-ordered **best-fit** allocator over 64 KiB-aligned `ID3D12Heap`
chunks, one chunk set per `HeapKind`:

- placement chooses the free range with the least leftover, breaking ties by lowest address, so a
  multi-megabyte texture does not split the only range large enough for a later streaming allocation;
- free coalesces with both neighbours and rejects anything that is not a live allocation (double free,
  overlap, out-of-chunk range, missing accounting);
- chunk capacity, allocated, free and largest-free-block bytes are reported per chunk and in aggregate.

### Chunk size classes

A new chunk is sized by `HeapSuballocator::suggest_chunk_bytes(request, alignment)`:

- the ladder is derived from `DeviceOptions::heap_chunk_bytes` (`B`): `max(64 KiB, B/16)`, `B/4`, `B`,
  `4B`, each rounded up to the 64 KiB placement alignment and forced strictly increasing;
- the selected class is the smallest one that can hold `max(request, alignment)`, so a 64 KiB texture
  with the default 16 MiB chunk size reserves a 1 MiB chunk instead of 16 MiB;
- a request (or required alignment) larger than the largest class gets a dedicated chunk rounded up to
  the placement alignment, so oversized and over-aligned resources still work;
- `MemoryStats::heap_size_classes` reports chunk count, capacity, allocated and free bytes per class,
  plus a `class_bytes == 0` entry for dedicated chunks. Every entry satisfies
  `allocated_bytes + free_bytes == capacity_bytes`.

`heap_chunk_bytes` is therefore a *scale*, not a fixed chunk size: a small allocation no longer drags
an entire chunk reservation with it.

### Empty-chunk reclamation and the quiescence proof

A chunk is only returned to the driver with proof that no submission can still reference it:

1. `HeapSuballocator::free` reports `chunk_became_empty`, the only moment a chunk can acquire a proof.
   A new allocation into the chunk, or a later free that empties it again, invalidates any old proof.
2. The device snapshots the **last submitted sequence of both queues** (`DIRECT` and `COPY`) at that
   moment and attaches it with `set_chunk_quiescence`. This covers every submission made before the
   chunk emptied, not merely the last resource that lived in it: a chunk whose last resource was
   destroyed while an unrelated upload was still in flight stays reserved.
3. `reclaimable_chunks(completed_direct, completed_copy)` returns only chunks whose proof both queues
   have completed past.
4. `retire_chunk` drops the capacity to zero, keeps the index slot so live blocks never shift, records
   the capacity as reclaimed, and the device releases the `ID3D12Heap` and clears its backing entry.

`Device::reclaim_empty_heap_chunks()` performs steps 3–4 and also runs before each new chunk
allocation, after `trim_vram_to_budget`, and when deferred frees complete, so capacity is reused
without the caller polling.

Reclamation is deliberately conservative: a chunk that no submission ever touched is still held until
both queues drain past the snapshot. A queue-wide sequence is the only proof that does not depend on
trusting per-resource bookkeeping, and being late is the only safe error when the alternative is
releasing a heap the GPU still reads.

`MemoryStats` exposes `heap_reclaimed_bytes`, `heap_reclaimed_chunk_count`,
`heap_pending_reclaim_chunk_count` (empty chunks still waiting for their proof) and
`empty_heap_chunk_count`, alongside `heap_capacity_bytes`, `heap_allocated_bytes`, `heap_free_bytes`
and `heap_largest_free_block_bytes`. `heap_allocated_bytes + heap_free_bytes == heap_capacity_bytes`
still holds — retired chunks have zero capacity and are counted in `heap_reclaimed_bytes` — and the
device test asserts it.

### What remains open

- No compaction or defragmentation: best fit plus coalescing only, and a dedicated oversized chunk is
  not split into smaller classes.
- Reclamation is whole-chunk only. A chunk that keeps one long-lived resource is never released even
  when the rest of it is idle.
- `Device` exposes the direct-queue fence publicly but not the COPY-queue fence; reclamation observes
  both internally, and callers that need copy completion use `wait_idle`.
- No performance claim: this branch records no new timing measurements for the allocator changes.

## 7. Mip streaming and memory-reclaiming eviction (Milestone 4)

Whole-texture residency (`Evict`) never released VRAM: it unpins the resource. Mip demotion was also
bookkeeping only — the SRV was clamped and `mip_clamped_texture_count` incremented while the
high-resolution mips stayed allocated. Milestone 4 makes dropping mips actually return memory.

### The split

`Device::create_streaming_texture2d(width, height, format, resident_mips[, mip_levels])` creates a
sampled texture as two placed resources in the same suballocator:

- **high-resolution resource**: mips `[0, resident_mips)`, i.e. the bulk of the bytes;
- **mip tail**: the remaining (small) mips, created as its own resource with the reduced base extent
  and `MipLevels = mip_levels - resident_mips`. The tail is pinned in the residency table, because it
  is what keeps the texture sampleable when the high mips are gone.

In-memory layouts are still computed from the full chain, so `Texture2D::mip_levels()`,
`upload(..., mip)`, `readback(..., mip)` and `copy_texture_region` keep addressing global mip
indices; the device maps each mip to its resource and local subresource index.

### Eviction and promotion

- `evict_texture_mips(texture)` waits for both queues (the proof that nothing can read the
  high-resolution resource), releases it through the normal fence-guarded block release, and zeroes
  its capacity. `MemoryStats::heap_allocated_bytes` drops by the resource's `SizeInBytes`, and the
  emptied chunk becomes reclaimable through the Milestone 3 quiescence path. Returns the reclaimed
  bytes.
- `promote_texture_mips(texture)` reallocates the high-resolution resource from the same head
  descriptor with **undefined contents** and returns the bytes allocated. The caller re-uploads the
  mips; a streaming path does that as they come back into view. There is no hidden CPU mirror.
- `set_texture_first_resident_mip` on a streaming texture performs a real eviction when the new
  first resident mip is in the tail, and records the tail-relative clamp. Lowering it again without
  a promotion raises `std::logic_error`, because the data is gone.

### Semantics the caller can rely on

- Reading, uploading, copying or barrier-transitioning a mip in an evicted high-resolution resource
  throws `std::logic_error`; it never touches a released resource.
- A blit (and `present`) of a streaming texture whose high mips are evicted clamps to the first
  resident mip and counts a `mip_clamped_blit_count`. For a texture created with plain
  `create_texture2d`, the residency clamp stays advisory and the data is still intact, so blits keep
  the requested mip.
- `texture_first_resident_mip` returns the first globally resident mip (tail base plus any recorded
  tail-relative clamp); `is_texture_resident` reports whether the high-resolution resource is present.

### What remains open

- Budget trimming does not yet pick streaming textures for automatic eviction; `trim_vram_to_budget`
  still only demotes bookkeeping and evicts whole heaps. M7 owns the policy.
- Promotion does not re-supply contents; M5 owns asynchronous streaming of the promoted mips.
- Eviction drains both queues, so it is a frame-boundary operation, not a per-draw one.
- Eviction granularity is the split point chosen at creation; there is no arbitrary per-mip sliding
  window. No performance claim is made: this branch records no new timing measurements.

## 8. Asynchronous mip streaming (Milestone 5)

`Device::stream_texture_mips(texture, span<TextureMipUpload>)` is the streaming entry point. It is a
batch API, not a per-mip one:

1. an evicted streaming texture is promoted first, because the high-resolution resource must exist
   before any copy can target its mips;
2. each mip's tightly packed payload is validated against that mip's dimensions and format, then
   copied into the staging ring (the caller's buffer is not retained);
3. the copies are submitted on the dedicated COPY queue and the call returns the COPY-queue fence
   covering the batch, or `0` for an empty batch.

Ordering is the same contract as `enqueue_upload`: a blit or readback that touches the texture waits
on its pending copy fence, so a draw submitted right after a batch observes the streamed bytes.
`Device::wait_copy_fence(value)` observes the returned fence without draining the direct queue, which
keeps streaming completion off the render thread's critical path.

`MemoryStats::streamed_mip_count` and `streamed_bytes` count what was submitted (not what completed).
The batch is still a sequence of per-mip `CopyTextureRegion` submissions sharing the staging ring, so
a batch larger than the ring falls back exactly like any other upload and is counted in
`staging_fallback_allocations`.

What this does not do: it does not decide which mips a texture needs. That policy (view-driven, budget
aware) belongs to M7, and the caller remains responsible for choosing the resident split at creation
and for promoting before sampling an evicted mip.

## 9. Budget-driven residency (Milestone 7)

`Device::trim_vram_to_budget` is now two-stage:

1. **Mip eviction** (`evict_streaming_mips_for_budget`). Live streaming textures are registered with
the device at creation. Candidates are unpinned textures whose high-resolution resource is resident,
sorted by the residency table's last-used frame; they are evicted in that order until live usage is
at or below 85% of the effective budget (an explicit target, else `budget_override_bytes`, else the
DXGI budget).
2. **Heap/resource trim**. The residency controller's existing LRU plan (whole heaps and standalone
resources) runs afterwards for whatever the mip pass could not recover.

Live usage for the mip pass is suballocator allocated bytes + the staging ring + resident standalone
resources. It deliberately excludes reserved chunk capacity: releasing a high-resolution resource
returns its block to the suballocator immediately, while the chunk owning it stays until the
Milestone 3 quiescence proof allows retirement. Using capacity as the metric would make a mip
eviction look like it recovered nothing and evict every streaming texture in the list.

Consequences the caller should know:

- Pinning a streaming texture (`set_texture_pinned`) protects its high-resolution resource from both
  passes.
- The policy has no visibility input. It uses LRU only, so the renderer must `touch_resource` a
  texture it is actually drawing when it wants it to stay hot.
- Eviction drains both queues (correctness over latency). Budget trims are a frame-boundary cost.
- Nothing restores the mips automatically: promotion and `stream_texture_mips` are the caller's
  streaming policy, and sampling an evicted texture clamps to the tail in the meantime.
- No performance claim: the trim path records no new timing measurements.

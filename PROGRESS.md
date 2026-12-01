# Project 6 progress

## Antigravity live integration

- Adaptive GPU budget recovery is checkpointed at `61eb854`. The previous save run showed sustained black-screen periods, continued shader work and local GPU memory above budget. The leased adaptive run confirmed DXGI-driven pool placement and a complete live startup frame trace. The Player1 screen is blocked by the Windows firewall prompt. World correctness and sustained 30 FPS remain open. See the [recovery notes](HANDOFF_ANTIGRAVITY_INTEGRATION.md#december-1-adaptive-budget-recovery).
- `300852f` was reproduced with an exact x64 Release bridge DLL. The trace validator found one complete game-originated native buffer lifecycle and one correlated XCL-presented frame. The session exited during offline loading with `DXGI_ERROR_INVALID_CALL` after 24,000 confirmed presents. The next live run uses D3D12 validation.
- The branch includes verified fixes for launch dispatch, allocation of initially absent high mips, and fence-gated native texture retirement. The Project 6 fixture can restore a high mip without modifying the initialized tail.
- M11 remains open for correct offline world rendering, measured end-to-end memory reduction, and dynamic mip promotion for live XCL-bound textures. M10 and M8 remain gated on M11 stability. See the [Antigravity handoff](HANDOFF_ANTIGRAVITY_INTEGRATION.md).


## Live RAGE integration

Continuation branch `codex/live-rage-integration` carries the repaired
experimental host onto consolidated main `79a269e`. Follow the
[live checklist](MISSION_LIVE_INTEGRATION.md) and
[handoff](HANDOFF_LIVE_INTEGRATION.md) for the current evidence and gates.

The live XCL source observer identified original slot 133 buffer creations
at `0x1e8684c` and `0x006dd85`. It observed title-created DIRECT, COMPUTE,
and COPY queues on the same XCL device. Project 6 resource substitution
remains open.

## Consolidated main foundation

- PRs #10, #7 and #9 landed in that order. The verified code baseline is
  `07247fc`. The strict x64 Release build passed 30/30 CTests and 32/32 Python
  tests, plus the leased RTX validation suite.
- The authored recorder remains incomplete at native bind. The experimental
  cooperative host is isolated at `87d485d`. Its live Project 6 trace
  contained only the header.
  [Consolidation handoff](HANDOFF_PR_INTEGRATION.md)

## PR #6 review fixes

- Reproduced the findings in a detached worktree at `06721b2`. The new checks
  detected failed staging rollback, early release of an unfenced target
  allocation, sampling without initialized mips, incorrect fallback after a
  full GPU copy, lost promotion pins, and failure to repair a native cache
  payload rejected by the driver.
- COPY slots retain all targets and fallback staging before execution. A
  pre-execute failure rolls back the provisional ring slice without advancing
  the fence sequence. An executed batch with a failed signal poisons the
  queue and retains its references and heap allocation until a teardown fence
  or device removal. The regression injects both failures on WARP and RTX.
- Whole-mip writes propagate readiness. Partial copies preserve initialization
  only when the untouched bytes were already defined. An uninitialized
  streaming chain rejects blit or readback when no suitable mip is ready.
- The pipeline library releases before its borrowed bytes. A driver-rejected
  payload in a valid envelope rebuilt once, repaired the file, and gave the
  next device a cache hit. Pinning during head eviction survives promotion
  and prevents trim until the texture is unpinned.
- Fresh x64 MSVC 19.44.35229 Release with `/W4 /WX /EHsc /GR` passed 23/23
  CTests. Under the shared GPU lock, correctness, memory manager, and transfer
  passed with GPU validation on PCI `10de:25a2` (RTX 3050 Laptop).

The goal is a standalone compatibility layer that runs the target Xbox renderer
on a Windows PC. Completion requires gameplay on the verified title build,
correct rendering, stable sessions, and measured performance on the target
hardware.

## Historical Windows host checkpoint (PR #7)

- Matched the pinned local executable SHA-256 and compared all 37 missing
  regular imports against XCL `d52ff48`. XCL's offline XUser and unavailable
  XStore leave the exact build's original-entitlement launch path unresolved.
  The last observed title attempt remains the stock loader's `0xC0000135`.
- Verified the title's storage factory IID and 32 MiB staging call statically.
  The host adapter passed the owned fixture and the standalone Microsoft
  DirectStorage 1.2.3 check. Strict x64 MSVC Release passed 25/25 CTests with
  and without the optional SDK. Guest import binding and live renderer
  events remain open.
  [XCL comparison](docs/XCL_PROVIDER_COMPARISON.md) ·
  [Integration handoff](HANDOFF_INTEGRATION.md#xcl-and-storage-provider-checkpoint)
- After authorization was confirmed, the pinned XCL offline launch with
  on-demand shader translation entered the exact title and reached
  `PresentX` after 6.087 s. Closing the window returned exit code 0
  after 1,361 reported presents. This is the XCL diagnostic baseline.
  Project 6 still needs a real buffer event through its own callbacks.
  [Launch evidence](docs/XCL_PROVIDER_COMPARISON.md#observed-offline-xcl-launch)

## Native integration milestones (`rage-native-integration`)

- PR #4 merged as `63c3539`. The merge commit and `259699f` have identical
  trees. Integration now includes `origin/main` and continues in draft PR #5.
- The worktree starts from `259699f`, including XMem G1–G3. The build-locked
  diagnostic DLL and CLI passed strict MSVC Release and all 16 CTest cases.
  The read-only file and non-executing image-map checks passed on the local
  exact title executable. Both verified 20 x64 entry ranges and eight renderer
  storage locations. The mapped probe matched all 20 entry prefixes.
- The actual draw call sites pass `RenderCtx` and a dirty-bit mask. Their
  command-list helper takes the embedded pool address and publishes through
  the outer context. See [RAGE runtime diagnostics](docs/RAGE_RUNTIME_DIAGNOSTICS.md).
- Compact `PRIV` direct records now decode constants, root SRVs and root UAVs
  and serialize to desktop D3D12 root signature 1.1. All 18 strict MSVC CTest
  cases passed. A read-only native round trip covered all ten compact records
  in the pinned EXE. Each binds `t0, space3` with visibility ALL and with no
  static samplers. Tables and static samplers still need verified records.
- SDK DXC `10.0.26100.0` rejected the same ten original SM 6.6 shader containers
  and their claimed bitcode. Each contains an Xbox XDAT extension and declares
  a four-byte LLVM payload without the bitcode magic. Desktop root translation
  succeeded independently. Execution of these programs requires native shader
  lowering or a separately verified intact DXIL source.
- XDAT extraction follows a bounded XBCH range on either side of the bitcode
  and exposes complete FSSM instruction words. The first exact Float32 `32_R`
  pixel variant compiles through Windows SDK DXC and disassembles to a scalar
  flat input and scalar output. All 19 strict CTest cases passed. The compatible
  path covers this content digest and export variant only.
  [Native shader bring-up](docs/NATIVE_SHADER_BRINGUP.md)
- D3D12 WARP drew with the translated Float32 title shader and compact root
  signature. Restoring the unread `SV_Position` input resolved the original
  vertex-to-pixel register alignment. The authored fixture read back three
  bit-exact FP32 values. All 19 strict CTest cases passed again.
- Cooperative passive sessions verify mapped callers and snapshot selected
  `RenderCtx` fields at the two observed draw sites. The exact non-executing
  map and authored contexts passed positive and denial checks, and the strict
  CTest suite passed 20/20. The buffer and texture creation contracts now
  distinguish failed creation, borrowed backing and ownership before pairing.
- The recorded UInt32 pixel shader also lowers to desktop DXIL. WARP
  passed exact R32_UINT readback with the original PRIV root signature and
  authored vertices. The fixture detected incorrect numeric conversion.
  All 20 strict CTest cases passed. The paired original vertex shader and
  game-provided source resource were the next validation targets.
- The exact paired original vertex shader now lowers to `vs_6_0`. It reads
  `SV_VertexID` and two attribute regions from the original `t0, space3` raw
  binding. Desktop WARP ran both lowered original shader stages with the VS
  `PRIV`, recorded 10 by 12 target and authored root buffer. Both the valid
  and missing-varying cases matched all 120 pixels. All 20 strict CTest cases
  passed. Both draws also matched every pixel on RTX 3050 Laptop (`10de:25a2`)
  under the shared lease, with zero D3D12 GPU-based validation errors. The
  original game-provided backing and draw start are still needed.
- The bridge now decodes the verified `grcBuffer` DWORD count and low-12-bit
  stride correctly. It keeps the original backing extent alongside the
  aligned resource width. All 20 strict CTest cases passed, including fixtures
  for large element counts, stride flags, both alignment paths and overflow.
- The cooperative callback verifies the `grcBuffer` call and tail thunk and
  pairs same-thread entry and return observations. Authored fixture results
  distinguish failed, backing-only, and resource-bearing returns in an exact
  non-executing title mapping. Resource retirement preserves newer address
  registrations when an older handle retires. All 20 strict CTest cases passed.
- `ScarlettRhiBridge` can register an observed object and original resource
  with its distinct guest CPU and GPU addresses and an explicit initial
  backing snapshot. WARP verified the bytes, refused address collisions,
  and kept a reused lifetime isolated from an older fence retirement.
  The same Scarlett ABI suite passed with GPU validation on RTX 3050 Laptop
  under the shared hardware lease.
- The exact probe now checks 21 entry prefixes and four `grcBuffer` release
  call sites. The opt-in callback created, uploaded, read back, and retired a
  native resource via `ScarlettRhiBridge` on WARP with the exact title mapped
  without execution and authored buffer metadata and contents. All 20 strict
  CTests passed. Live acceptance still needs an authorized host event and a
  genuine game-generated frame.
- The passive single-plane `PresentX` callback pairs original frame metadata
  with the signed HRESULT at a verified submit-worker call. The exact
  non-executing image fixture exercised valid, rejected, cancelled, and failed
  invocations. Queue submission, fence completion and scanout are separate
  events and remain unverified in the live title.

- Both original stages for a second trace-linked draw now run against a native
  `A8_UNORM` target. WARP and RTX 3050 matched every alpha byte of both
  3840×2160 fixture draws and the red-channel control failed as expected.
  All 20 strict CTests passed and D3D12 GPU validation reported zero errors.
- The mapped nonindexed dispatch at `0x0bff03` records vertex count, instance
  count and first vertex after validating the original command-list identity.
  The authored test verifies a nonzero first vertex and denials for a wrong
  list and wrong site. Static lifecycle evidence now distinguishes checked
  device initialization, resource reset and stale global slots after shutdown.
- The inline nonindexed emission now captures the same draw range before
  command-cursor publication. The exact mapped harness accepted both packet
  headers and rejected invalid cursor advances and start instances. All 20
  strict CTests passed.
- The lifecycle callback now observes the checked device return, subsystem
  return and outer shutdown entry. The exact non-executing map verified nine
  renderer slots and the checked shutdown tail chain. The authored result
  cases distinguished device success and failure from unchecked EAX. Strict
  Release and all 20 CTests passed. Live device ownership remains open.
- One verified graphics root SRV binding observes the original guest GPU
  address before either recording path. The exact mapped WARP fixture
  resolved root parameter zero to the paired native buffer and rejected a
  different parameter or address. Strict Release and all 20 CTests passed.

## Verified baseline

- Descriptor write notifications and the reference snapshot scan have portable tests.
- The read-only PE inventory passed synthetic PE32 and PE32+ tests, including
  malformed inputs. It found five named graphics imports in the local x64
  image. `dumpbin` confirmed the names and table locations. A before-and-after
  SHA-256 comparison confirmed identical input bytes.
- MSVC Release with `/W4 /WX /EHsc` and all ten CTest cases pass locally. The mapped CBV ring
  preserves distinct constants across four WARP draws that reuse two slots.
  The same pixel checks pass natively on the RTX 3050 Laptop GPU (PCI
  `10DE:25A2`, subsystem `13B61462`, NVIDIA driver `610.78`). The DXGI label
  `NVIDIA GeForce RTX 4090` is a local nickname.
  D3D12 GPU-based validation recorded zero errors for both adapters.
- Host descriptor tables serialize to D3D12 root signatures. The native WARP
  test checks range order, register spaces, offsets, visibility, and all four
  descriptor kinds. The blit binds the translated SRV/CBV table and matches
  all expected pixels on WARP and the hardware adapter.
- Draws and compute use a shared descriptor slot implementation. WARP
  compute verifies 384 bytes across four workloads using two slots, distinct
  inputs and sampler modes, and SRV/UAV references that survive through the
  fence. The dispatch test passed 20 consecutive standalone runs.
- A bounded RGBA8 subresource view preserves source offsets and pitches. WARP
  and RTX readback matched rows from a source whose width, offset and pitch
  exercise different padding from the D3D12 copy footprint. The portable test
  also passed in MSVC Win32 and checked width-to-byte overflow.
- The RTX 3050 Laptop completed three synthetic 1080p runs of 1,920 blits each.
  Each run verified all 16,588,800 readback bytes. For batches of 16, the
  median queue-completion times were 1.78–2.03 ms and p95 was 2.86–3.33 ms.
  The two local-memory samples in each run returned 29,122,560 bytes of usage
  against a 3,531,289,396-byte budget.
- A separate profiled run verified all 1,920 RTX timestamp pairs and pixels.
  The sum of GPU intervals around draws and barriers was 206.675 ms, or
  107.643 µs per blit. The WARP stress test also verifies timestamp retirement.
- Queued texture uploads keep both the staging and target resources alive
  through the copy fence. D3D12 validation passed on WARP and RTX, and the
  complete round trip passed 20 more times on RTX. The draw test replaces the
  CPU source bytes after enqueue and verifies both in-flight upload results.
- Typed texture replay accepts ordered create, upload, draw, capture and release
  commands with explicit IDs. WARP and RTX GPU validation passed replay of three
  chained blits, byte-exact captures and recovery from invalid commands.
- Five trace-derived linear copies pass on WARP and RTX with GPU validation.
  They cover RGBA8 UNORM 64×128, sRGB RGBA8 64×150, R32 float 64×320, and
  RGBA32 float 5×1 and 1×1. The two float readbacks return exactly 80 and 16
  logical bytes. The original trace supplied format and shape. The tests use
  authored bytes and select subresource zero.
- The two-buffer DXGI surface submitted five 160×96 frames on hidden WARP and
  five on a visible RTX window. Both runs used GPU-based validation. This
  checks presentation submission and HWND/resource validation.
- The synthetic BC1 atlas passed strict MSVC Release and GPU-based validation
  on WARP and RTX 3050 Laptop (PCI `10DE:25A2`). A 16×12 source copies five
  blocks into a 32×20 atlas through an interior box and an aligned edge box.
  Packed readback verifies the source and every atlas byte, including the
  untouched blocks. Invalid bounds, alignment, resources, and formats are
  rejected before D3D12 command recording. All ten CTest cases passed.
- Typed replay now accepts packed texture uploads and region copies. WARP and
  RTX GPU validation passed a 20×12 BC1 atlas replay with nonzero copy offsets,
  preserved sentinel blocks, ordered captures after source release, and a full
  copy into a fresh texture. All ten CTest cases passed again.
- Typed replay also submits a BC1 shader resource view through the native
  fullscreen draw. WARP and RTX GPU validation passed. All 240 decoded RGBA8
  pixels matched the authored interior colors and untouched white blocks.
- BC1 uploads, readbacks, and copies now select a mip explicitly. WARP and RTX
  passed GPU validation for a padded 6×10 mip edge, 1×2 and 1×1 tail mips, and
  copies between distinct mips of the same resource. The test checks all ten
  subresources byte-for-byte. All ten CTest cases passed.
- Typed replay preserves mip identity in copy inputs and captures. Its
  initialization checks follow each mip independently. The authored BC1
  replay verifies exact packed results across three captured levels, including
  a copy between levels of the same texture. WARP and RTX GPU validation and
  the ten-case CTest suite passed.
- The shader inventory recognizes legacy SHDR/SHEX and DXIL program metadata,
  preserves unknown part tags, and rejects malformed ranges and overlaps.
  Strict GCC with UBSan and all eleven strict MSVC CTest cases passed.
  Windows SDK FXC and DXC builds of an authored pixel shader reported shader
  models 5.0 and 6.0, respectively.

## Engine-level RHI replacement milestones (`rhi-replacement` off `a8d3fd5`)

- **`08e5553` (`docs`)**: Mapped the Scarlett `game_scarlett_master.exe` RAGE
  `sga`/`grc` subsystem boundary against GDKX `261000` (`d3d12_xs.h`, `xg_xs.h`)
  and `dumpbin /DISASM` captures in [ENGINE_RHI_BOUNDARY.md](docs/ENGINE_RHI_BOUNDARY.md),
  [RHI_FUNCTION_MAP.md](docs/RHI_FUNCTION_MAP.md),
  [INTEGRATION_PLAN.md](docs/INTEGRATION_PLAN.md), and
  [GRAPHICS_CORRECTNESS.md](docs/GRAPHICS_CORRECTNESS.md).
- **`919b750` (`project6_xbox_texture_layout`)**: Implemented portable RDNA2 XG
  texture layout, mip-tail-first packing, `bytes_from_mip`, and `detile`/`tile`
  in [xbox_texture_layout.hpp](include/project6/xbox_texture_layout.hpp) and
  [xbox_texture_layout.cpp](src/xbox_texture_layout.cpp).
  `p6_xbox_texture_layout_test` passes all 21 AMD `addrlib` FNV-1a vectors,
  partial streaming mip truncation, and dual-plane `D32_FLOAT_S8X24_UINT` layout checks.
- **`d63fcf2` (`project6_shader_container`)**: Extended [shader_container.hpp](include/project6/shader_container.hpp),
  [shader_container.cpp](src/shader_container.cpp), and [shader_inventory.cpp](tools/shader_inventory.cpp)
  to parse `RTS0` root signatures, `PSV0` validation metadata (`rt_size` 48 & 52+),
  `ISG1`/`OSG1`/`PSG1` signature counts, Xbox `XDAT`/`XBCH`/`xbop`/`FSPX` markers,
  and `SGD5` (`0x000D_DCE7`) deflate record envelopes. Verified against Windows SDK
  `10.0.26100.0` `dxc.exe` `vs_6_0`/`ps_6_0`/`cs_6_0` CSO outputs and synthetic tests.
- **`f33d0f7` (`project6_rhi`)**: Extended [rhi.hpp](include/project6/rhi.hpp) and
  [d3d12_device.cpp](src/d3d12_device.cpp) with `Bgra8Unorm`, `Bgra8Srgb`, `Rgba16Float`,
  `Bc3Unorm`, `Bc5Unorm`, `Bc7Unorm`, `Device::format_support`, and resident-mip SRV
  clamping (`BlitOptions::source_mip` -> `MostDetailedMip` + matching subresource barriers).
  `rhi_correctness_test` passes on both WARP and hardware `--validate`, proving an
  uninitialized mip-0 `64x64` Xbox `Sw4KBS` `BC3` texture detiled from `mip 2` renders
  exact mip-2 texels instead of black.
- **`e01f31c` (`project6_scarlett_abi`)**: Added separate opt-in build-locked Scarlett
  ABI adapter [scarlett_rhi_adapter.hpp](include/project6/scarlett_rhi_adapter.hpp) /
  [scarlett_rhi_adapter.cpp](src/scarlett_rhi_adapter.cpp) enforcing target PE identity
  (`TimeDateStamp = 0x6af783d4`, `ImageBase = 0x140000000`, SHA-256), strongly typed
  guest CPU/GPU/host IDs, `[0x9E1DAC0..+0x9E1DAC8] -> +0x9E1DAD0` linear pool VA
  translation, verified `grcBuffer` (`+0x08`) / 14-byte `grcTexture` (`+0x38..+0x45`)
  decoding, console format fallbacks (`B5G6R5`/`B5G5R5A1`/`R9G9B9E5`/`D+UAV`), explicit
  transfer direction logging, and fence-deferred retirement.
- **`0b7d934` (`project6_shader_container`)**: Added zero-dependency RFC 1951 inflate
  (`BTYPE=0/1/2`) and zlib Adler-32 verification in [shader_container.cpp](src/shader_container.cpp),
  implementing runtime `0xDCE7` (`0x000D_DCE7`/`0x0003_DCE7`, matching `0x51189f0`) and
  `SGD5` unpacking, `XBCH -> FSSM` stage decoding, and `PRIV` (`0xDC 0xE2`, `0x0fa09f0`)
  compact root signature metadata parsing, plus verified `RenderCtx`/`PRIV`/`0xDCE7` binary
  offsets in [RHI_FUNCTION_MAP.md](docs/RHI_FUNCTION_MAP.md).
- **`cc017aa` (`project6_rhi`)**: Added `D32Float` (`DXGI_FORMAT_R32_TYPELESS` + `D32_FLOAT`
  DSV clear + `R32_FLOAT` SRV), `R32Uint`, `R9G9B9E5SharedExp`, `Device::clear_depth`,
  `Device::copy_reinterpret` (GPU-buffer bitcast across same-bpp formats), and `ID3D12PipelineLibrary`
  blit PSO cache export/reload with corrupt-blob fallback. Confirmed live `R9G9B9E5SharedExp`
  capabilities differ between WARP (`sampled=1, rt=1`) and hardware RTX (`sampled=1, rt=0`).
- **`16baf13` (`project6_scarlett_abi`)**: Wired Depth+UAV twin allocation/sync
  (`create_depth_stencil_from_raw` / `sync_depth_uav_twin`), `written_as=42` (`R32_UINT`) ->
  `read_as=67` (`R9G9B9E5_SHAREDEXP`) GPU reinterpret copies, and `0xDCE7` runtime shader
  unpack + caching into `ScarlettRhiBridge`, verified on both WARP and hardware `--validate`.

- **`d3d1569`** (`project6_vram`, `src/vram_manager.cpp`)**: Native PC memory manager.
  [vram_manager.hpp](include/project6/vram_manager.hpp) / [vram_manager.cpp](src/vram_manager.cpp)
  add `BoundedStagingRing` (aligned contiguous slices, fence-tracked head/tail reclamation,
  wrap-around), `HeapSuballocator` (per-`HeapKind` chunk free-lists with coalescing frees), and
  `ResidencyController` (LRU eviction planning, mip-tail clamping, pinning).
  [d3d12_device.cpp](src/d3d12_device.cpp) adds a dedicated `D3D12_COMMAND_LIST_TYPE_COPY` queue
  with four allocator/list slots, a persistently mapped 16 MiB `D3D12_HEAP_TYPE_UPLOAD` staging
  ring, GPU-side `Queue::Wait` fences in both directions, `CreatePlacedResource` suballocation over
  `CreateHeap` chunks (committed fallback above one chunk), `MakeResident`/`Evict` residency,
  `IDXGIAdapter3::QueryVideoMemoryInfo` budget trimming, and
  `Device::enqueue_upload`/`advance_frame`/`trim_vram_to_budget`/`memory_stats`.
  `rhi_memory_manager_test` streams 24 textures through a 256 KiB ring without a single committed
  staging fallback, evicts cold heaps under a 2 MiB simulated budget, promotes on reuse with
  byte-exact contents, and checks placed-block reclamation on destruction.

- **`820f760` (`project6_scarlett_abi`)**: `ScarlettRhiBridge` gained a typed XMem layer
  (`xmem_virtual_alloc`/`free`, `xmem_allocate_physical_pages`/`free`, `xmem_map_physical_pages`/
  `unmap`, `xmem_write_mapped`/`read_mapped`, `xmem_lock_pages`/`unlock_pages`, `xmem_flush_pages`,
  `xmem_working_set_statistics`, `xmem_trim_to_budget`) in
  [scarlett_rhi_adapter.hpp](include/project6/scarlett_rhi_adapter.hpp) /
  [scarlett_rhi_adapter.cpp](src/scarlett_rhi_adapter.cpp). Physical pages are real placed device
  buffers inside `HeapSuballocator` chunks; guest writes are sliced into the bounded `UPLOAD`
  staging ring on the dedicated COPY queue; locks pin pools through `MakeResident`; budget pressure
  uses `trim_vram_to_budget`. `Device` also exposes `set_buffer_pinned`/`is_buffer_resident`.
  `p6_scarlett_abi_test` now covers reservation overlap/alignment rejection, 64 KiB page granularity,
  zero-fill, cross-mapping writes, working-set statistics in bytes and pages, page-lock pinning,
  cold-heap eviction with promotion back to byte-exact contents, and exact suballocator return on
  free; `--xmem-throughput` measures the staging path (RTX 3050 Laptop `--hardware --validate`:
  16 MiB in 1.690 ms, 9,468.02 MiB/s, 0 fallbacks; WARP: 7.804 ms, 2,050.23 MiB/s).
  Unadapted `XMemMapPhysicalPagesScatter`, devkit tools memory and CRT-style `XMemAlloc` are
  documented gaps in [RAGE_NON_RHI_DEPENDENCIES.md](docs/RAGE_NON_RHI_DEPENDENCIES.md) and rejected
  explicitly rather than stubbed.

- **XMem G1–G3 closure (`project6_scarlett_abi`)**: `xmem_map_physical_pages_scatter`,
  `xmem_tools_memory_available`/`xmem_tools_working_set_bytes`/`xmem_fill_tools_memory`/
  `xmem_transfer_tools_memory`, and `xmem_alloc`/`xmem_free` are implemented on the existing page
  table, bounded staging ring and `HeapSuballocator` — still one suballocator, one ring and one
  residency table, with no CPU shadow copy. Scatter tiles committed runs from any pools after
  validating pool bounds, reservation containment and overlap; tools memory requires an explicitly
  configured `xmem_tools_working_set_bytes` and moves at most the verified 16 MiB block; CRT
  allocations carve a committed reservation from the configured
  `xmem_arena_base`/`xmem_arena_span` with full rollback on failure. Unconfigured retail defaults
  keep raising explicit `std::logic_error`s instead of inventing capacity. `p6_scarlett_abi_test`
  now covers scatter round-trip/routing plus rejection cases, the deterministic unavailable tools
  path and the staged/capped transfer, and aligned CRT alloc/free with 2 MiB alignment, exact heap
  return, arena VA reuse and double-free rejection.

- **Native memory workstream (`native-memory`, worktree `D:\Project 6\rhi-memory`)**: the memory
  layer below Codex's integration boundary was audited and hardened, and the host memory contracts
  were made explicit. See [HANDOFF_MEMORY.md](HANDOFF_MEMORY.md) and
  [MEMORY_ARCHITECTURE.md](docs/MEMORY_ARCHITECTURE.md) §5–§6.
  - **Correctness fixes with regression tests**: the destruction path no longer shares the auto-reset
    fence event with a blocked submitting thread (and its wait gives up on device removal); a failed
    `CreatePlacedResource` now returns its suballocated range instead of leaking it; heap chunks are
    rounded to the 64 KiB placement alignment and an allocation larger than the default chunk gets a
    dedicated chunk instead of escaping the pool; `HeapSuballocator::free` rejects double, overlapping,
    out-of-chunk and unmapped frees instead of corrupting the free list; chunk index overflow is
    guarded; the deferred-free list is reclaimed on release and on statistics; reported local usage
    now covers the persistent staging ring; the mip-tail clamp no longer underflows for single-mip
    entries.
  - **Allocator**: address-ordered best fit over 64 KiB-aligned `ID3D12Heap` chunks with coalescing
    free, per-chunk and aggregate free/largest-free-block statistics, and chunk capacity from a
    size-class ladder derived from `heap_chunk_bytes` (small resources reserve small chunks;
    oversized or over-aligned requests get dedicated chunks). Empty chunks are returned to the
    driver only behind a two-queue quiescence proof: the last submitted sequence of both queues at
    the moment the chunk emptied, so work still in flight anywhere blocks reclamation. Reclamation
    runs before new chunk allocation, after budget trimming and when deferred frees complete, and
    `MemoryStats` reports per-class capacity, reclaimed bytes/chunks and pending reclamations.
  - **Mip streaming**: `create_streaming_texture2d` splits a chain into an evictable high-resolution
    placed resource and an always-resident tail. `evict_texture_mips` drains both queues, returns the
    high-mip block (so `heap_allocated_bytes` really drops) and leaves the tail sampleable; blits of
    an evicted texture clamp to the first resident mip, and `promote_texture_mips` reallocates the
    resource for a caller re-upload. Evicted-mip reads/uploads throw instead of touching freed memory.
    `stream_texture_mips` batches those re-uploads on the COPY queue (promoting first when needed)
    and returns a fence that `wait_copy_fence` observes without draining the direct queue.
  - **RDNA2 decode**: `detile`/`tile` no longer call `element_offset()` per texel. Linear layouts copy
    rows, tiled layouts use a separable per-mip x scatter table plus one y scatter per row and keep
    the block column incremental, and element copies dispatch on a constant size. Measured with the
    test's `--bench`: 15.7–16.6x on a 2048x2048 BC1 64KB_S layout, 6.9x on 1024x1024 RGBA8 4KB_S and
    4.1–4.7x on 1280x720 BC3 4KB_D versus the previous per-texel loop, with byte-identical output
    checked against a reference loop.
  - **Native descriptor management**: `project6::rhi::DescriptorAllocator` (portable) and
    `detail::DescriptorPool` (one shader-visible CBV/SRV/UAV heap) own descriptor memory: first-fit
    allocation over a sorted free list for deterministic lowest-index reuse, adjacent-range
    coalescing, generation-checked leases, and recycle only after the release fence completes. Each
    texture caches its SRV with a `(epoch, mip, format, resource)` version; `blit`/`present` reuse the
    cached view, rewrite it when the binding changed, and eviction/promotion bump the epoch so the
    same slot rebinds to the tail or the new high-resolution resource without leaking or sampling a
    freed resource. `MemoryStats` reports pool capacity/live/peak plus update/reuse/release counts.
    Covered by the new `rhi.descriptor_allocator` case and `test_descriptor_pool_rebinding`.
  - **Persistent pipeline cache**: `BlitPipeline` now owns its `ID3D12PipelineLibrary` and a
    versioned descriptor of the PSO: a key over the serialized root signature, compiled vertex and
    pixel bytecode, RTV format/sample count, adapter vendor/device/subsystem and pipeline name. The
    serialized library travels in an envelope (magic, format version, key, payload length, FNV-1a
    checksum) stored atomically at `%LOCALAPPDATA%\Project6\pipeline-cache\blit.pso` (overridable via
    `DeviceOptions::pipeline_cache_path`, disable with `enable_pipeline_cache=false`). The blob is
    decoded and validated before a library is created from it; a missing, corrupt, truncated,
    version-mismatched or key-mismatched file is rejected, the PSO is compiled fresh and the file
    replaced, so a bad blob cannot leave a half-initialized device.
    `Device::pipeline_cache_stats()` reports status/key/hits/misses/rebuilds. Covered by
    `rhi.pipeline_cache` and a five-device persist/recreate/hit/corrupt/truncate sequence in
    `rhi.warp.correctness`.
  - **Streaming preflight and batched copies**: `stream_texture_mips` validates the whole batch
    (range, tight packing, duplicate mips) before any promotion, barrier or submission, so rejected
    input produces no promotion, no COPY work, no counter movement and no heap change. Tail-only
    batches never promote the evicted head resource. Accepted copies are recorded into one staging
    slice, one COPY command list and one fence (one submission for an N-mip batch, vs one per mip),
    and every target stays alive in the copy slot until that fence completes. Mip content validity is
    tracked explicitly and cleared on eviction/promotion, so a blit advances past a mip without
    contents instead of sampling uninitialized or freed memory.
  - **Descriptor lifetime**: exact-extent lease validation rejects interior/shorter/longer leases, and
    the descriptor pool is paged (256 entries per page, on demand up to 16 pages) so more than 256
    simultaneous live sampled textures work, with recycled pages and `descriptor_pool_reuses`
    accounting. 300-live-texture coverage lives in `test_descriptor_pool_paging`.
  - **Residency policy and monitoring**: `trim_vram_to_budget` evicts unpinned streaming textures'
    high-resolution mips by LRU until live usage is at or below 85% of the budget, then falls back to
    the whole-heap trim; capacity is deliberately not the metric. `Device::performance_snapshot()`
    reports per-interval COPY submissions, uploaded/streamed bytes, eviction/promotion counts, heap
    usage and the frame rate implied by `advance_frame` (CPU-side instrumentation, not GPU timing).
  - **Memory contracts**: `project6::memory::CpuOwnedMemory` (VirtualAlloc reservation, arbitrary
    power-of-two alignment, optional `PAGE_GUARD` overrun page) for engine memory that genuinely needs
    a dereferenceable CPU pointer, `DirtyRegionTracker`, and `Device::create_mapped_upload_buffer` /
    `create_mapped_readback_buffer` / `readback(MappedBuffer)` for persistent CPU visibility. No CPU
    mirror of GPU-local memory and no fabricated CPU-side GPU addresses.
  - **Verification**: from-scratch clean `/W4 /WX /EHsc /GR` Release build; `ctest -C Release`
    **18/18** on WARP with the new `rhi.heap_allocator`, `rhi.descriptor_allocator` and
    `rhi.pipeline_cache` cases and the extended memory-manager/correctness tests (streaming
    preflight, descriptor paging, XMem and residency cases included); the branch is fully pushed to
    `native-memory` (`02154f5`), the `main...native-memory` compare reports `Able to merge` (36
    commits, 24 files); the GitHub PR itself is still pending because there is no `gh` CLI or token on
    this machine;
    `rhi_memory_manager_test --hardware
    --validate` and `p6_scarlett_abi_test --hardware --validate` passed on the RTX 3050 Laptop with
    GPU-based validation. No new timing measurements were taken on this branch, so no speedup is
    claimed.

### Latest clean strict verification (`/W4 /WX /EHsc /GR`)

- Fresh configure + Release build from scratch in a clean directory with `/W4 /WX /EHsc /GR`: succeeded.
- `ctest --test-dir build-clean -C Release --output-on-failure`: **15/15 passed** (adds `rhi.warp.memory_manager`) in 2.51 s.
- Hardware `--validate` on DXGI `NVIDIA GeForce RTX 4090` (PCI `10de:25a2`, subsystem `13b61462`, LUID `0x12f4f`, 3962 MiB VRAM):
  - `rhi_transfer_test.exe --hardware --validate`: passed, 0 D3D12 validation errors.
  - `rhi_texture_replay_test.exe --hardware --validate`: passed.
  - `rhi_correctness_test.exe --hardware --validate`: passed.
  - `rhi_memory_manager_test.exe --hardware --validate`: passed.
  - `p6_scarlett_abi_test.exe --hardware --validate` (now including the adapted XMem layer): passed, 0 D3D12 validation errors.
  - `p6_scarlett_abi_test.exe --hardware --validate --xmem-throughput`: 16 MiB staged in 1.690 ms (9,468.02 MiB/s), 0 committed staging fallbacks.
  - `rhi_presentation_test.exe --hardware --hidden --validate`: passed (`submitted=5, occluded=0`; earlier occluded runs were the non-interactive display state, not this path).
  - `rhi_blit_stress.exe --hardware 120 16 --gpu-timing`: passed 1,920 1080p blits in 243.565 ms (`7882.900` blits/s, queue `p50=1.937 ms`, `p95=2.693 ms`, `mean 105.305 us/blit`, `usage=46,039,040` / `budget=3,531,289,396` B, all 16,588,800 readback bytes verified). Milestone H baseline on the same workload was 283.637 ms / `6769.228` blits/s / `114.048` us per blit. The higher usage is the fixed 16 MiB staging ring plus one lazily reserved heap chunk per `HeapKind`.

## Backlog

| Priority | Work | Acceptance evidence |
| --- | --- | --- |
| 1 | Replace RAGE `sga`/`grc` init, resource, view, PSO, command, barrier, and present entry points in an opt-in DLL/hook harness locked to `0x6af783d4`. | Hooked subsystems (`0x2478440`, `0x006dc20`, `0x193de10`, `0x501f530`, `0x0fa09f0`, `0x2479760`, `0x247fd30`, `0x032520`, `0x4dbce00`, `0x2481e90`) redirect to `ScarlettRhiBridge` + `project6::rhi` without modifying game binaries on disk. |
| 2 | Decode remaining compact `PRIV` (`0x55ac630`) root-parameter payload & inline descriptor slots (`[buf+0x38]`) + Wave64→Wave32 shader lowering for pre-compiled `FSSM`/`FSPX` passes. | Reconstruct full `D3D12_ROOT_SIGNATURE_DESC` from synthetic `PRIV` bytes and verify lowered PC DXIL PSO creation + cached `ID3D12PipelineLibrary` execution on RTX. |
| 3 | Drive the completed XMem layer (G1 scatter, G2 tools working set, G3 CRT arena) from the detoured guest call sites. | Guest `xmem.dll` call sites resolve through the same placed/staging/residency machinery on RTX 3050 4 GB with GPU validation; measured against a reference workload. |
| 4 | Exercise live target-title startup, streaming, visible 1080p presentation, and performance profiling (including future DLSS SR / Frame Generation hookability). | Repeatable 1080p route on target PC showing correct textures, frame-time percentiles, VRAM <= 4 GB, and `rhi_presentation_test --hardware --require-visible --validate` submitting visible frames. |

## Reference evidence

The pinned renderer map's five graphics import thunks resolve to the named
IAT slots in the local x64 image. The local GDKX documentation and public
XG sample describe separate layout and subresource metadata. A real tiled
fixture still needs its mode, format, mip, array and plane selections, byte
offsets, and a matching linear reference. Command captures need queue order
and retirement alongside typed descriptors, constants and resource IDs.
[Microsoft XG sample](https://learn.microsoft.com/en-us/samples/microsoft/xbox-gdk-samples/xtexconv/)

Existing VIctory logs under `D:\gta 6` include window-reported FPS, process
memory samples, and render traces. The comparison run needs a repeatable
1080p gameplay route with build settings, fixed landmarks, and per-present
frame times. The existing API trace reports texture updates after initial
upload and a VRAM-pressure warning. Include internal render scale, mip settings,
and streaming behavior in the matched route.

The copy shapes come from the local VIctory `run-28dd71e7` frame 16000
operation trace. Texture uploads report destination location kind, so the
host test reduces them to one subresource. The logged float readbacks
explicitly identify subresource zero and their tight guest row sizes.
[Filtered reference log](docs/evidence/victory-reference.log)

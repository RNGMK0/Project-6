# Project 6 handoff

## Current foundation

Start from `main` at the consolidated code baseline `07247fc`. PRs #10,
#7 and #9 are merged. The [consolidation handoff](HANDOFF_PR_INTEGRATION.md)
records the strict build, local and hosted tests, and RTX validation.
Use the branches and worktrees below when reproducing their historical
milestones. The cooperative title host remains experimental and isolated.

Follow [AGENTS.md](AGENTS.md) for source and evidence rules, [PROGRESS.md](PROGRESS.md)
for milestone status, and the RAGE engine reverse-engineering docs in `docs/` before
extending the runtime adapter or D3D12 backend.

## Native integration worktree

`D:\Project 6\rhi-integration` tracks `rage-native-integration` from
`origin/rhi-replacement` at `259699f`. `D:\Project 6\rhi` is Freebuff's
worktree. The integration runtime's passive probe now verifies the title's
file identity, 22 x64 entry ranges, and nine renderer storage locations.
All 22 entry prefixes matched in a non-executing Windows image mapping.
The probe and corrections to the `RenderCtx` contract are documented in
[RAGE runtime diagnostics](docs/RAGE_RUNTIME_DIAGNOSTICS.md).
The static [renderer lifecycle notes](docs/RAGE_RENDERER_LIFECYCLE.md) record
the device initializer, shutdown and display reset contracts.

The compact `PRIV` direct-parameter translator round-tripped ten original root
descriptions through desktop D3D12 1.1. The ten accompanying programs lack valid
LLVM bitcode and failed the SDK DXIL validator. The recorded `R32_UINT` draw's
two XDAT shader programs now lower to desktop DXIL. With the original VS root
signature and an authored raw buffer, WARP verified every pixel of two passes.
The integration PR targets `main` after PR #4 merged.
[Integration PR #5](https://github.com/RNGMK0/Project-6/pull/5)

The next live milestone is a typed event from a cooperative offline host that
preserves title licensing. The native bridge now accepts eligible original
buffer lifetimes through the verified opt-in callbacks. See the prioritized backlog in
[HANDOFF_INTEGRATION.md](HANDOFF_INTEGRATION.md).

## Reproduce the verified baseline

On Windows with MSVC, the Windows SDK (`10.0.26100.0`), and CMake:

```powershell
cmake -S . -B build-strict -A x64 -DCMAKE_CXX_FLAGS="/W4 /WX /EHsc /GR"
cmake --build build-strict --config Release --parallel
ctest --test-dir build-strict -C Release --output-on-failure
.\build-strict\Release\rhi_transfer_test.exe --hardware --validate
.\build-strict\Release\rhi_texture_replay_test.exe --hardware --validate
.\build-strict\Release\rhi_correctness_test.exe --hardware --validate
.\build-strict\Release\rhi_memory_manager_test.exe --hardware --validate
.\build-strict\Release\p6_scarlett_abi_test.exe --hardware --validate
.\build-strict\Release\rhi_blit_stress.exe --hardware 120 16 --gpu-timing
```

### Observed verification results (clean `/W4 /WX /EHsc /GR` build)

- **`ctest --test-dir build-clean -C Release --output-on-failure`** (fresh configure + Release build from scratch with `/W4 /WX /EHsc /GR`): **15/15 passed** in 2.51 s:
  `rhi.descriptor_writes`, `rhi.constant_ring`, `rhi.pe_imports`, `rhi.shader_container`,
  `rhi.linear_texture`, `rhi.xbox_texture_layout`, `rhi.warp.root_signature`,
  `rhi.warp.descriptor_dispatch`, `rhi.warp.transfer_roundtrip`, `rhi.warp.texture_replay`,
  `rhi.warp.presentation` (`--hidden`), `rhi.warp.blit_stress`, `rhi.warp.correctness`,
  `rhi.warp.memory_manager`, `rhi.warp.scarlett_abi_adapter`.
- **Hardware `--validate`** on PCI `10de:25a2` (subsystem `13b61462`, LUID `0x12f4f`,
  3962 MiB dedicated VRAM, DXGI label `NVIDIA GeForce RTX 4090`):
  - `rhi_transfer_test.exe --hardware --validate`: passed (`D3D12 GPU-based validation reported no errors`).
  - `rhi_texture_replay_test.exe --hardware --validate`: passed.
  - `rhi_correctness_test.exe --hardware --validate`: passed (BGRA8 swizzle, RGBA16F HDR, BC5/BC7, Xbox `Sw4KBS` `BC3` mip-2 resident-clamped blit, `D32Float` depth clear -> `R32Uint` twin, `R32Uint` -> `R9G9B9E5SharedExp` GPU reinterpret blit, and `ID3D12PipelineLibrary` warm PSO cache export/reload).
  - `p6_scarlett_abi_test.exe --hardware --validate`: passed (build-lock, opt-in guard, `0x9E1DAC0..0x9E1DAD0` linear pool VA translation, raw `grcBuffer`/`grcTexture` decode, `Sw4KBS` detile + mip-clamped blit, Depth+UAV twin clear/sync, `written_as=42 -> read_as=67` reinterpret blit, `0xDCE7` runtime shader unpack/cache, fence-deferred retire).
  - `rhi_memory_manager_test.exe --hardware --validate`: passed (256 KiB staging ring across 24 async texture uploads with zero committed fallbacks, cold-heap `Evict` under a 2 MiB simulated budget, `MakeResident` promotion with byte-exact contents, in-flight-upload destruction reclaiming its placed block).
  - `p6_scarlett_abi_test.exe --hardware --validate`: passed, including the adapted XMem layer (24 reserved guest pages, 18 committed physical pages in 2 one-MiB heap chunks, 39 pages staged through a 256 KiB ring with 0 fallbacks, locked pool resident while a cold 16-page pool was evicted and promoted back byte-exact, suballocated blocks returned exactly on free).
  - `p6_scarlett_abi_test.exe --hardware --validate --xmem-throughput`: 16 MiB guest range staged in 1.690 ms (`9,468.02 MiB/s`, 0 fallbacks, `staged_bytes=33,554,432`). WARP was 7.804 ms (`2,050.23 MiB/s`).
  - `p6_scarlett_abi_test.exe --hardware --validate` (G1–G3): scatter tiling across three pools with routing verification and rejection cases, configured tools transfer through the bounded ring, CRT arena alloc/free with 2 MiB alignment, exact heap return and VA reuse — passed with 0 D3D12 validation errors.
  - `rhi_blit_stress.exe --hardware 120 16 --gpu-timing`: completed 1,920 1080p blits in 243.565 ms (`7882.900` blits/s, queue `p50=1.937 ms`, `p95=2.693 ms`, mean GPU interval `105.305 us/blit`, local usage `46,039,040` B vs budget `3,531,289,396` B, all `16,588,800` readback bytes verified). The Milestone H baseline on the same workload was 283.637 ms / `6769.228` blits/s / `114.048` us.
  - `rhi_presentation_test.exe --hardware --hidden --validate`: exited 0 (`submitted=5, occluded=0`). `--require-visible` still needs an unlocked interactive desktop session.
- **Offline inspection verification**:
  - `p6_pe_import_inventory.exe "D:\XBOX DUMP PROJECT 6\XBOX DUMP PROJECT 6\game_scarlett_master.exe" --graphics` confirmed `machine=0x8664`, `timestamp=0x6af783d4`, `image_size=0xb06d000`, and exact IAT slots for the 5 `d3d12_xs.dll`/`xg_xs.dll` graphics imports.
  - `p6_shader_inventory.exe` parsed Windows SDK `10.0.26100.0` `dxc.exe` `vs_6_0`/`ps_6_0`/`cs_6_0` containers (`PSV0` `rt=52`, `RTS0 v2`, `ISG1`/`OSG1`, `DXIL`).

## Git branch & commits (`rhi-replacement` pushed to `https://github.com/RNGMK0/Project-6.git`)

1. `08e5553` — `docs: map Scarlett RAGE RHI boundary, integration plan, and correctness contracts`
2. `919b750` — `feat(xbox): add RDNA2 XG tiled texture layout decoder and detile/tile tests`
3. `d63fcf2` — `feat(inspection): parse RTS0, PSV0, ISG1/OSG1, Xbox XDAT/xbop/FSPX, and SGD5 envelopes`
4. `f33d0f7` — `feat(rhi): add BGRA8/RGBA16F/BC3/BC5/BC7 formats, resident-mip SRV clamping, and GPU correctness test`
5. `e01f31c` — `feat(scarlett_abi): add opt-in build-locked Scarlett RAGE ABI adapter skeleton`
6. `e46e8f0` — `docs: record verified Scarlett RHI boundary, tests, and Codex handoff`
7. `0b7d934` — `feat(shader_container): add RFC 1951 inflate, 0xDCE7/XBCH/FSSM unpacker, and PRIV root sig parser`
8. `cc017aa` — `feat(rhi): add D32Float depth clear, R9G9B9E5/R32Uint reinterpret copies, and ID3D12PipelineLibrary cache`
9. `16baf13` — `feat(scarlett_abi): add Depth+UAV twin sync, written_as=42 reinterpret bridge, and 0xDCE7 shader cache`
10. `d3d1569` — `feat(rhi): add async copy queue, bounded staging ring, placed-heap residency, and VRAM budget trimming`
11. `820f760` — `feat(scarlett_abi): back the XMem layer with the native staging ring, placed heaps, residency and budget trim`

## Key reverse-engineering findings (target `game_scarlett_master.exe`)

- Exact build lock: `ImageBase = 0x140000000`, `TimeDateStamp = 0x6af783d4`, SHA-256 `E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993`, BLAKE3 `b99f876b74d4a77f03af5f878223b27bd647b5c35a79d5decd9f716504239e93`.
- Verified RAGE `sga`/`grc` subsystem boundary (all COM slot byte offsets verified against GDKX `261000` `d3d12_xs.h`/`xg_xs.h`):
  - Init / reset / shutdown: `0x19f4df0`, `0x24781d0`, `0x2478440` (`D3D12XboxCreateDevice` -> `0x75DF048`), `0x2479690`, `0x248b570`, `0x2473560`.
  - Linear GPU pool VA translation (`0x1e6c110` / `0x006dc20`): `[0x9E1DAC0..0x9E1DAC0+0x9E1DAC8) -> +0x9E1DAD0`.
  - Buffers / textures / views: `0x006dc20` (`grcBuffer +0x08..+0x20`), `0x193de10` (`grcTexture +0x38..+0x45`, `[+0x44]&0x10` streaming placed, `[+0x44]&8` dynamic), `0x4ecc940` (`texDesc -> D3D12_RESOURCE_DESC`), `0x16f7100` (`XGCreateTextureComputer`), `0x501f530`/`0x0164ee0` (`CreateSRV +0x90` / `CreatePlacedRawSRVX +0x230` + `clwb`).
  - Shaders & PSOs: `0x0fa09f0` (`DXBC`+`PRIV` `0xDC 0xE2` root sigs deserialized by `0x55ac630`), `0x2479760`+`0x086f090` (`0x2B0`-byte PSO stream), `0x086f8e0`+`0x51189f0`->`0x025d6a0` (`0x000D_DCE7` deflate / `0x0003_DCE7` copy), `0x247fd30` (compute PSO), `0x0b5a5d0` (prewarm).
  - Command recording, barriers & present: `0x0188430` (`ResetX`), `0x0032520`/`0x0032130` (`RenderCtx +0x12320..+0x127C8` draw flush & root args), `0x248ca90..0x248d500` (dispatch/draw/ExecuteIndirect), `0x4dbce00` (640-caller state tracker `[ctx+0x1220C]` + `[0x14A943AC0]`), `0x2481e90` (96x72B lock-free submit/present thread `ExecuteCommandLists2X` / `PresentX`).

## Unresolved problems & next actionable tasks for Codex

1. **Runtime Detour / Opt-In Loader Harness**:
   - Implement a separate opt-in loader DLL (out of tree from `project6_rhi`) verifying `0x6af783d4` at process init and detouring `RHI_FUNCTION_MAP.md` (`0x2478440`, `0x006dc20`, `0x193de10`, `0x501f530`, `0x0fa09f0`, `0x2479760`, `0x247fd30`, `0x032520`, `0x4dbce00`, `0x2481e90`) into `ScarlettRhiBridge`.
   - Finish decoding compact `PRIV` parameter records inside `0x55ac630` and inline descriptor slots (`[buf+0x38]`, `[0x75DF000..0x75DF048]`).
2. **Runtime `FSSM`/`FSPX` -> PC DXIL Wave32 Lowering**:
   - Extend the opt-in shader path to convert/lower pre-compiled `FSSM`/`FSPX` shaders (when non-DXIL) or rewrite Wave64 shader masks into Wave32-compatible DXIL for RTX `10de:25a2` and cache via `ID3D12PipelineLibrary`.
3. **XMem UMA Adaptation** *(implemented)*:
   - `ScarlettRhiBridge::xmem_*` now serves `XMemVirtualAlloc/Free`, `XMemAllocatePhysicalPages`/`FreePhysicalPages`, `XMemMapPhysicalPages`/`Unmap`, CPU read/write behind the UMA pointer, page locks, working-set statistics and budget trim through the native staging ring, placed heaps, residency controller and `trim_vram_to_budget`. Tests and measurements are recorded in [MEMORY_ARCHITECTURE.md](docs/MEMORY_ARCHITECTURE.md) §4.
   - G1–G3 closed on the same machinery: `XMemMapPhysicalPagesScatter` tiles committed 64 KiB runs through the existing page table, devkit tools memory (G2) is an explicitly configured host working set that reports unavailable by default and moves at most the verified 16 MiB block through the staging ring, and CRT-style `XMemAlloc`/`XMemFree` plus a null-base `XMemVirtualAlloc` carve committed reservations from the configured guest arena with full rollback. No second allocator, ring or shadow copy was added, and unconfigured retail defaults still raise explicit errors. See [RAGE_NON_RHI_DEPENDENCIES.md](docs/RAGE_NON_RHI_DEPENDENCIES.md) §2 and [MEMORY_ARCHITECTURE.md](docs/MEMORY_ARCHITECTURE.md) §4. No VIctory memory/transfer baseline exists in the repo to compare against.

4. **Async Copy Queue & 4 GB VRAM Residency Pool** *(implemented in Milestone I)*:
   - `src/d3d12_device.cpp` now owns a dedicated `D3D12_COMMAND_LIST_TYPE_COPY` queue, a bounded `UPLOAD` staging ring, cross-queue `Queue::Wait` fences, placed-heap suballocation, `MakeResident`/`Evict` residency, and `IDXGIAdapter3` budget trimming (`Device::memory_stats`, `trim_vram_to_budget`, `advance_frame`). Verified on WARP and hardware with GPU-based validation.
   - Remaining follow-up: route the RAGE `xmem`/UMA shim paths through this manager and compare transfer overhead with the VIctory reference workload.
5. **Visible Interactive Presentation Check**:
   - Re-run `.\build-strict\Release\rhi_presentation_test.exe --hardware --require-visible --validate` in an active unlocked desktop session.

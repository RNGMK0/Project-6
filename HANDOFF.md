# Project 6 handoff

Follow [AGENTS.md](AGENTS.md) for source and evidence rules, [PROGRESS.md](PROGRESS.md)
for milestone status, and the RAGE engine reverse-engineering docs in `docs/` before
extending the runtime adapter or D3D12 backend.

## Reproduce the verified baseline

On Windows with MSVC, the Windows SDK (`10.0.26100.0`), and CMake:

```powershell
cmake -S . -B build-strict -A x64 -DCMAKE_CXX_FLAGS="/W4 /WX /EHsc /GR"
cmake --build build-strict --config Release --parallel
ctest --test-dir build-strict -C Release --output-on-failure
.\build-strict\Release\rhi_transfer_test.exe --hardware --validate
.\build-strict\Release\rhi_texture_replay_test.exe --hardware --validate
.\build-strict\Release\rhi_correctness_test.exe --hardware --validate
.\build-strict\Release\p6_scarlett_abi_test.exe --hardware --validate
.\build-strict\Release\rhi_blit_stress.exe --hardware 120 16 --gpu-timing
```

### Observed verification results (clean `/W4 /WX /EHsc /GR` build)

- **`ctest --test-dir build-strict -C Release --output-on-failure`**: **14/14 passed** in 0.52 s:
  `rhi.descriptor_writes`, `rhi.constant_ring`, `rhi.pe_imports`, `rhi.shader_container`,
  `rhi.linear_texture`, `rhi.xbox_texture_layout`, `rhi.warp.root_signature`,
  `rhi.warp.descriptor_dispatch`, `rhi.warp.transfer_roundtrip`, `rhi.warp.texture_replay`,
  `rhi.warp.presentation` (`--hidden`), `rhi.warp.blit_stress`, `rhi.warp.correctness`,
  `rhi.warp.scarlett_abi_adapter`.
- **Hardware `--validate`** on PCI `10de:25a2` (subsystem `13b61462`, LUID `0x12f4f`,
  3962 MiB dedicated VRAM, DXGI label `NVIDIA GeForce RTX 4090`):
  - `rhi_transfer_test.exe --hardware --validate`: passed (`D3D12 GPU-based validation reported no errors`).
  - `rhi_texture_replay_test.exe --hardware --validate`: passed.
  - `rhi_correctness_test.exe --hardware --validate`: passed (BGRA8 swizzle, RGBA16F HDR, BC5/BC7, and Xbox `Sw4KBS` `BC3` mip-2 resident-clamped detile->upload->blit->readback).
  - `p6_scarlett_abi_test.exe --hardware --validate`: passed (build-lock, opt-in guard, `0x9E1DAC0..0x9E1DAD0` linear pool VA translation, raw `grcBuffer`/`grcTexture` decode, `Sw4KBS` detile + mip-clamped blit, fence-deferred retire).
  - `rhi_blit_stress.exe --hardware 120 16 --gpu-timing`: completed 1,920 1080p blits in 230.721 ms (`8321.736` blits/s, queue `p50=1.937 ms`, `p95=1.984 ms`, mean GPU interval `103.735 us/blit`, local usage `29,126,656` B vs budget `3,531,289,396` B, all `16,588,800` readback bytes verified).
  - `rhi_presentation_test.exe --hardware --validate`: exited 0 (`submitted=0, occluded=5`); `--require-visible` failed in this non-interactive session because `Present()` returned `DXGI_STATUS_OCCLUDED` on all 5 frames. Run `--require-visible` from an unlocked interactive desktop session.
- **Offline inspection verification**:
  - `p6_pe_import_inventory.exe "D:\XBOX DUMP PROJECT 6\XBOX DUMP PROJECT 6\game_scarlett_master.exe" --graphics` confirmed `machine=0x8664`, `timestamp=0x6af783d4`, `image_size=0xb06d000`, and exact IAT slots for the 5 `d3d12_xs.dll`/`xg_xs.dll` graphics imports.
  - `p6_shader_inventory.exe` parsed Windows SDK `10.0.26100.0` `dxc.exe` `vs_6_0`/`ps_6_0`/`cs_6_0` containers (`PSV0` `rt=52`, `RTS0 v2`, `ISG1`/`OSG1`, `DXIL`).

## Git branch & commits (`rhi-replacement` off `a8d3fd5`)

1. `08e5553` — `docs: map Scarlett RAGE RHI boundary, integration plan, and correctness contracts`
   - Added [docs/ENGINE_RHI_BOUNDARY.md](docs/ENGINE_RHI_BOUNDARY.md), [docs/RHI_FUNCTION_MAP.md](docs/RHI_FUNCTION_MAP.md), [docs/INTEGRATION_PLAN.md](docs/INTEGRATION_PLAN.md), [docs/GRAPHICS_CORRECTNESS.md](docs/GRAPHICS_CORRECTNESS.md).
2. `919b750` — `feat(xbox): add RDNA2 XG tiled texture layout decoder and detile/tile tests`
   - Added [include/project6/xbox_texture_layout.hpp](include/project6/xbox_texture_layout.hpp), [src/xbox_texture_layout.cpp](src/xbox_texture_layout.cpp), [tests/xbox_texture_layout.cpp](tests/xbox_texture_layout.cpp); updated [CMakeLists.txt](CMakeLists.txt).
3. `d63fcf2` — `feat(inspection): parse RTS0, PSV0, ISG1/OSG1, Xbox XDAT/xbop/FSPX, and SGD5 envelopes`
   - Updated [include/project6/shader_container.hpp](include/project6/shader_container.hpp), [src/shader_container.cpp](src/shader_container.cpp), [tools/shader_inventory.cpp](tools/shader_inventory.cpp), [tests/shader_container.cpp](tests/shader_container.cpp).
4. `f33d0f7` — `feat(rhi): add BGRA8/RGBA16F/BC3/BC5/BC7 formats, resident-mip SRV clamping, and GPU correctness test`
   - Updated [CMakeLists.txt](CMakeLists.txt), [include/project6/rhi.hpp](include/project6/rhi.hpp), [src/d3d12_device.cpp](src/d3d12_device.cpp); added [tests/correctness.cpp](tests/correctness.cpp).
5. `e01f31c` — `feat(scarlett_abi): add opt-in build-locked Scarlett RAGE ABI adapter skeleton`
   - Updated [CMakeLists.txt](CMakeLists.txt); added [include/project6/scarlett_rhi_adapter.hpp](include/project6/scarlett_rhi_adapter.hpp), [src/scarlett_rhi_adapter.cpp](src/scarlett_rhi_adapter.cpp), [tests/scarlett_abi_adapter.cpp](tests/scarlett_abi_adapter.cpp).

## Key reverse-engineering findings (target `game_scarlett_master.exe`)

- Exact build lock: `ImageBase = 0x140000000`, `TimeDateStamp = 0x6af783d4`, SHA-256 `E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993`, BLAKE3 `b99f876b74d4a77f03af5f878223b27bd647b5c35a79d5decd9f716504239e93`.
- Verified RAGE `sga`/`grc` subsystem boundary (all COM slot byte offsets verified against GDKX `261000` `d3d12_xs.h`/`xg_xs.h`):
  - Init / reset / shutdown: `0x19f4df0`, `0x24781d0`, `0x2478440` (`D3D12XboxCreateDevice` -> `0x75DF048`), `0x2479690`, `0x248b570`, `0x2473560`.
  - Linear GPU pool VA translation (`0x1e6c110` / `0x006dc20`): `[0x9E1DAC0..0x9E1DAC0+0x9E1DAC8) -> +0x9E1DAD0`.
  - Buffers / textures / views: `0x006dc20` (`grcBuffer +0x08..+0x20`), `0x193de10` (`grcTexture +0x38..+0x45`, `[+0x44]&0x10` streaming placed, `[+0x44]&8` dynamic), `0x4ecc940` (`texDesc -> D3D12_RESOURCE_DESC`), `0x16f7100` (`XGCreateTextureComputer`), `0x501f530`/`0x0164ee0` (`CreateSRV +0x90` / `CreatePlacedRawSRVX +0x230` + `clwb`).
  - Shaders & PSOs: `0x0fa09f0` (`DXBC`+`PRIV` root sigs), `0x2479760`+`0x086f090` (`0x2B0`-byte PSO stream), `0x086f8e0`+`0x51189f0`->`0x025d6a0` (zlib inflate `0xDCE7` `SGD5` containers), `0x247fd30` (compute PSO), `0x0b5a5d0` (prewarm).
  - Command recording, barriers & present: `0x0188430` (`ResetX`), `0x0032520`/`0x0032130` (draw flush & root args), `0x248ca90..0x248d500` (dispatch/draw/ExecuteIndirect), `0x4dbce00` (640-caller state tracker `[ctx+0x1220C]` + `[0x14A943AC0]`), `0x2481e90` (96x72B lock-free submit/present thread `ExecuteCommandLists2X` / `PresentX`).

## Unresolved problems & next actionable tasks for Codex

1. **Runtime Detour / Opt-In Loader Harness (blocked until hooking mechanism & launch testing chosen)**:
   - Implement a separate opt-in loader DLL (out of tree from `project6_rhi`) verifying `0x6af783d4` at process init and detouring the `RHI_FUNCTION_MAP.md` table (`0x2478440`, `0x006dc20`, `0x193de10`, `0x501f530`, `0x0fa09f0`, `0x2479760`, `0x247fd30`, `0x032520`, `0x4dbce00`, `0x2481e90`) into `ScarlettRhiBridge`.
   - Decode exact fields of `0x75DF000..0x75DF048`, `RenderCtx` (`0x47AC0` bytes), and inline descriptors (`[buf+0x38]`, `[view+0x...]`) from disassembly before wiring live draw calls.
2. **Shader Decompression (`0xDCE7`) & Wave32 Normalization + Pipeline Cache**:
   - Extend `shader_container` or an opt-in shader translator library with zlib decompression for `0x000D_DCE7` (`SGD5`) / `XBCH` (`FSSM`) payloads, rewrite/re-validate any DXBC `PRIV` / `XDAT` / Wave64->Wave32 issues on RTX, and persist `ID3D12PipelineLibrary` caches.
3. **Depth+UAV Twin Sync, Format-Alias Bridge, and Async Copy Queue**:
   - Extend `project6::rhi::Device` with explicit DSV/UAV twin resources, buffer-assisted format reinterpretation copies (`R32_TYPELESS <-> R9G9B9E5`), dedicated copy-queue staging ring with cross-queue fences, and swap-chain presentation integration compatible with future DLSS SR / Frame Generation hooks.
4. **Visible Interactive Presentation Check & 4 GB VRAM Budget Profiling**:
   - Re-run `.\build-strict\Release\rhi_presentation_test.exe --hardware --require-visible --validate` in an active unlocked desktop session and add multi-resource 4 GB VRAM eviction/streaming stress tests.

# Project 6 Engine-Level Integration Plan

**Goal**: Preserve the original RAGE game logic and rendering pipeline while replacing its Scarlett (`d3d12_xs.dll` / `xg_xs.dll` / `xmem.dll`) backend beneath the RAGE `sga` / `grc` subsystem boundaries with Project 6's native Windows Direct3D 12 RHI.

---

## 1. Layered Architecture

```
┌─────────────────────────────────────────────────────────────────────────┐
│ game_scarlett_master.exe (Original RAGE Engine — preserved read-only)   │
│   World traversal, draw submission, grcTexture/grcBuffer descriptors,   │
│   engine resource state tracker ([0x14A943AC0]), .sgd5 shader packs     │
└───────────────────────────────────┬─────────────────────────────────────┘
                                    │  Engine-Level RHI Boundary
                                    ▼
┌─────────────────────────────────────────────────────────────────────────┐
│ Build-Specific Scarlett ABI Adapter (opt-in, separate from host RHI)    │
│   • Verifies PE identity (TimeDateStamp=0x6af783d4, SHA-256 E95020B2..) │
│   • Translates RAGE grcBuffer / grcTexture / View / PSO / Context structs│
│   • Maintains explicit GuestCpuVa <-> GuestGpuVa <-> HostResource table │
│   • Unpacks Xbox SGD5 (0x000D_DCE7) / DXBC / XDAT / FSSM / FSPX assets  │
│   • Detiles pre-tiled disk-streamed XG RDNA2 textures once on upload    │
└───────────────────────────────────┬─────────────────────────────────────┘
                                    │  Portable Host C++ API
                                    ▼
┌─────────────────────────────────────────────────────────────────────────┐
│ Project 6 Portable RHI (`include/project6/`)                             │
│   Device, Buffer, Texture2D, WindowSurface, TextureViews, Descriptor    │
│   tracking, Root Signatures, Xbox Tiled Layout & Shader Inspection      │
└───────────────────────────────────┬─────────────────────────────────────┘
                                    │
                                    ▼
┌─────────────────────────────────────────────────────────────────────────┐
│ Windows Direct3D 12 Backend (`src/`)                                     │
│   Direct/Copy/Upload queues, fence lifetime tracking, typed view heaps, │
│   DXGI swap chain (flip-discard), WARP + RTX hardware validation        │
└─────────────────────────────────────────────────────────────────────────┘
```

---

## 2. Why Subsystem Replacement Beats Low-Level Emulation

From VIctory's runtime telemetry (`victory-azter` / `victory-low-end-pc/RESULTS.md` on 4 GB cards), intercepting at `d3d12_xs.dll` forces an emulator to reconstruct engine semantics after losing them:
1. Shadow page fault write-watching & CPU-GPU synchronization (`relay_copy`, `landing`) consumes ~17–28 ms/frame CPU overhead and 1.6–1.9 GB/frame of bus traffic.
2. Scanning 32-byte Xbox inline descriptor pages every draw adds ~0.9 ms CPU + stalled waits.
3. Title-side CPU swizzling (`0x16f7100` `XGCreateTextureComputer::CopyIntoSubresource`) wastes CPU cycles swizzling textures just for the host to detile them back!
4. Pre-compiled GFX10 native shaders (`FSSM`/`FSPX`) must be decoded and re-targeted from Wave64 to Wave32 on NVIDIA RTX GPUs.

Replacing at RAGE's **`sga`/`grc` subsystem boundaries** solves all four structurally:
- `0x006dc20` (`buffer_create`) & `0x193de10` (`tex_create`) directly allocate native PC `ID3D12Resource` buffers/textures without UMA page watchdogs or CPU `XGCreateTextureComputer` swizzle passes (`[+0x44] & 8` dynamic textures stay purely linear until D3D12 copy-queue upload).
- Pre-tiled streamed assets (`[+0x44] & 0x10`) detile deterministically *once* via Project 6's `xbox_texture_layout` decoder before `CopyTextureRegion`, clamping `MostDetailedMip` to resident levels.
- `0x501f530` / `0x006dc20` views map directly to PC descriptor tables without 32-byte inline hardware descriptor scanning.
- `0x4dbce00` (engine resource state tracker, 640 callers) gives explicit per-resource state intent directly to D3D12 barriers.

---

## 3. Staged Replacement Milestones

### Stage 1 — Binary Contract & Inspection Tooling *(Implemented + Extending)*
- **Executable Guard**: Never patch or attach to an unverified binary. Verify `TimeDateStamp == 0x6af783d4` and `SHA-256 == E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993` (and keep PE import & shader inspectors runnable offline against synthetic fixtures).
- **IAT & Middleware Inventory**: `project6_pe_imports` + `p6_pe_import_inventory` covers `d3d12_xs.dll`, `xg_xs.dll`, `xmem.dll`, `XboxBvhBuilder.dll`, `amd_fidelityfx_loader_xbox.dll`, `Bink2Scarlett.dll`, `XCRDAPI.dll`, `GameInput.dll`.

### Stage 2 — Address Space & Resource Lifetime Contract *(Implemented + ABI Adapter)*
- Treat **Guest CPU VA**, **Guest GPU VA**, and **Host `ID3D12Resource`** as strictly separate strongly-typed identities (`GuestMemoryMap` in `scarlett_rhi_adapter`).
- Reproduce RAGE's verified pool offset check (`[0x9E1DAC0..0x9E1DAC0+0x9E1DAC8] -> +0x9E1DAD0`) strictly inside the opt-in Scarlett ABI adapter so guest pointers resolving into buffers/textures look up the exact host `Buffer` / `Texture2D` without raw pointer casting.
- Enforce queue fence completion tracking (`wait_idle` / fence-tagged retirement rings) before destroying any host buffer, texture, or upload staging slice.

### Stage 3 — Texture Layouts, Formats & Views *(In Progress)*
- Add portable XG RDNA2 layout / mip-tail-first / detile math (`include/project6/xbox_texture_layout.hpp`) validated against AMD `addrlib` vectors.
- Extend `project6::rhi` to support:
  - Resident `MostDetailedMip` clamped SRVs (`first_mip`) so streaming textures never sample unmapped mip 0.
  - Format fallback / stand-in mapping for console RT/UAV/DS formats (`B5G5R5A1`, `B4G4R4A4`, `R9G9B9E5`, 16-bit D/S) and Depth+UAV dual-plane twin separation.
  - Explicit subresource `RowPitch` alignment validation (`D3D12_TEXTURE_DATA_PITCH_ALIGNMENT = 256`, placement alignment `512`).

### Stage 4 — Shader Containers, Root Signatures & PSO Caching *(In Progress)*
- Extend `project6::inspection::shader_container` to extract root signature (`RTS0`), validation (`PSV0`), signatures (`ISG1`/`OSG1`/`PSG1`), and detect Xbox `XDAT`/`XBCH`/`FSSM`/`xbop`/`ACCC`/`FSPX` structures + `0x000D_DCE7` (`SGD5`) compressed payloads.
- Bridge `0x0fa09f0` (`DXBC`+`PRIV` root sig), `0x2479760` (`CreatePipelineState` `0x2B0`-byte stream), `0x247fd30` (`CreateComputePipelineStateX`), and `0x0b5a5d0` (PSO prewarm) to PC DXIL / SPIR-V-free native D3D12 PSOs with on-disk `ID3D12PipelineLibrary` caching.

### Stage 5 — Context Execution, Barriers & Presentation
- Bridge `0x2478440` (`device_init`), `0x248b570` (`shutdown`), `0x0188430` / `0x2474be0` (`ResetX`), `0x032520` / `0x032130` (graphics flush), `0x248c2a0` / `0x248c6b0` (compute), `0x248ca90..0x248d500` (draw/execute-indirect), `0x4dbce00` (barriers), and `0x2481e90` / `0x2483f40..0x24846d0` (`PresentX` -> `IDXGISwapChain3::Present`).

---

## 4. Target PC Optimization & Upscaler Readiness (Phase 5)

Target system: **Intel Core i7-13720H + NVIDIA GeForce RTX 3050 Laptop (4 GB VRAM) + 16 GB RAM + Windows 11 + Native D3D12**, aiming for stable **1080p** gameplay:
1. **4 GB VRAM Budget Management**: Avoid dual CPU+GPU shadows; stream high mip levels selectively using resident `MostDetailedMip` clamping and fence-gated upload heaps.
2. **Async Copy Queue Uploads**: Keep staging rings bounded (~32–64 MB transient upload budget) and overlap texture detile + copy-queue transfers with graphics queue execution via explicit copy->direct queue fences.
3. **Descriptor Reuse & PSO Caching**: Pre-warm core `0x0b5a5d0` PSOs on load via `ID3D12PipelineLibrary` / `ID3D12Device9` shader cache sessions to prevent frame-time hitches; use bounded ring-allocated descriptor slabs.
4. **DLSS Super Resolution / Frame Generation Compatibility**: Keeping swap chain presentation (`WindowSurface`), jittered projection/motion-vector/depth G-buffers, and command list submission (`ID3D12GraphicsCommandList`) cleanly separated in `project6::rhi` enables plugging NVIDIA Streamline / DLSS-SR directly at the post-G-buffer / pre-UI composite stage once core rendering correctness is validated.

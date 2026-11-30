# Engine-to-RHI Boundary (`game_scarlett_master.exe`)

**Document Status**: Phase 2 reverse-engineering baseline (reference binary observation; not yet runtime-hooked into the live title).  
**Target Title Build**:
- File: `game_scarlett_master.exe` (Xbox Series / Scarlett)
- Size: `120,181,760` bytes
- PE Header: PE32+ (`0x8664`), `TimeDateStamp = 0x6af783d4`, `ImageBase = 0x140000000`, `SizeOfImage = 0xb06d000`, 10 sections, `299,257` `.pdata` functions, 0 `.rdata` RTTI descriptors (`209` Xbox SDK RTTI strings in `.data` only)
- SHA-256: `E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993`
- BLAKE3: `b99f876b74d4a77f03af5f878223b27bd647b5c35a79d5decd9f716504239e93`

**SDK / Reference Corroboration**:
- GDKX `261000` Scarlett headers (`d3d12_xs.h`, `xg_xs.h`) for exact COM vtable byte offsets and `XG_*` layout structs.
- `victory-rhi` reference commit [`974deee3`](https://github.com/cyberclanker/victory-rhi/commit/974deee374351748c9c786415c976aa497b18e8c) and local `victory-azter` source/logs.

---

## 1. Architectural Conclusion

`game_scarlett_master.exe` uses RAGE's **`sga` / `grc` rendering hardware interface** layered directly over **Direct3D 12.X (`d3d12_xs.dll`)**, **`xg_xs.dll`**, **`xmem.dll`**, and middleware (`XboxBvhBuilder.dll`, `amd_fidelityfx_loader_xbox.dll`, `Bink2Scarlett.dll`, `XCRDAPI.dll`).

Rather than intercepting millions of low-level virtual memory writes (Xbox UMA shadow buffers) and 32-byte inline hardware descriptors like a console emulator, Project 6 can cleanly replace RAGE's **Scarlett backend subsystems** right below the platform-independent RAGE engine layer:

```
Common RAGE Engine (scene passes, shaders, grcTexture/grcBuffer descriptors, state tracker)
        │
        ▼   <── Engine / RHI Adapter Boundary (build-locked ABI bridge)
Project 6 Portable RHI (`include/project6/`)
        │
        ▼
Windows Direct3D 12 Backend (`src/`) + DXGI SwapChain ──► PC GPU (RTX 3050 / WARP)
```

Evidence in the binary shows RAGE *already* distinguishes platform-neutral engine descriptors (such as `[tex+0x38..0x45]` and `D3D12_RESOURCE_STATES`-like engine state indices at `0x14A943AC0`) from Scarlett-only D3D12.X fast-paths (e.g., `[device+0x18]` toggles between inline Xbox hardware descriptors and `ID3D12Device::CreateConstantBufferView` / `CreateShaderResourceView`).

---

## 2. Subsystem Boundary Analysis (12 Required Areas)

### 2.1 RHI Initialization & Shutdown
- **Init chain**: `0x22406f0 -> 0x43a4900 -> 0x5804360 -> 0x19f4df0` (`subsys_init`, `1191` B).
- `0x19f4df0` initializes:
  1. Engine resource state tracker table (`0x1f76810`).
  2. Pre-init descriptor/state slots (`0x24781d0`).
  3. Graphics device & queues (`0x2478440`, `4674` B).
  4. Main GPU physical page pool (`0x5c4ceb0 -> 0x1e6c110`).
  5. Post-init viewport/display globals (`0x2479690`).
  6. Initial PSO pre-warm (`0x0b5a5d0`, 6 core pipelines).
- **Shutdown**: `0x2497fc0 -> 0x2497a90 -> 0x248b570` (`2262` B) unregisters `PresentX(0, 0, 0)` on `0x8759FF8`, releases BVH builder (`XboxBvhBuilder::~XboxBvhBuilder`), tears down heaps/caches/queues, and frees virtual allocations (`VirtualFree`).
- **Reset / Rebuild**: `0x2473560` (vtable slot on `0x61ecd10`) -> `0x2473690` (teardown) and `0x2473850` (rebuild render targets/SRVs/views).
- **Suspend / Resume**: `0x2490080` invokes `CommandQueue::SuspendX` (`+0xB8`), `CommandQueue::ResumeX` (`+0xC0`), and `Device::ScheduleFrameEventX` (`+0x278`).

### 2.2 Rendering Device Creation
- `0x2478440` registers Win32 window class `"sgaWindowClass"` (`RegisterClassExA` / `CreateWindowExA` / `ShowWindow`), builds a `D3D12XBOX_CREATE_DEVICE_PARAMETERS` struct (`Version = 0x20004`, `GraphicsCommandQueueRingSizeBytes = 0x100000`, `ComputeScratchMemorySizeBytes`/`Flags` `0x20`), and calls `d3d12_xs.dll!D3D12XboxCreateDevice` with IID `0x61e0638`.
- The resulting `ID3D12Device11*` pointer is mirrored across **12 global pointers**: `0x75DF048` down through `0x75DEFF8` plus `0x8759D00`.
- `0x2478440` then creates:
  - Primary direct command queue (`0x8759FF8` via `+0x40` `CreateCommandQueue`),
  - 4 additional async/compute/copy queues (`0x75E7038..0x75E7050` via `+0x180` `CreateCommandQueueX`),
  - 4 `0x6050`-byte `QueueWrapper` objects (`0x68929D8..0x68929F0`) initialized by `0x5a86180`,
  - Command allocators/lists (`0x75E72A0[]` / `0x75E7300[]` via `+0x48` & `+0x248`), list caches (`0x75E7360` 512 slots, `0x75E7370` 64 slots),
  - Descriptor heaps & constant ring (`0x5c5ff00 -> 0x1e86440`),
  - `XboxBvhBuilder` (`0x6793f78 -> 0x75DF0A8`),
  - 8 query heaps (`0x247af60 -> 0x2481aa0`),
  - 5 `ExecuteIndirect` command signatures (`0x75E75D8..0x75E75F8` via `+0x148` `CreateCommandSignature`).
- Also calls `Device::ScheduleFrameEventX` (`+0x278`) and optional `SetDriverHintX` (`+0x188`) during init.

### 2.3 Internal Graphics Interfaces & Virtual Function Tables
Observed RAGE `.rdata` vtables (`0x61e0340..0x61e0780` and `0x61ecc80..0x61ed050`):

| `.rdata` Vtable | Initialized By | Engine Role | Observed Slots |
|---|---|---|---|
| `0x61e0340` | `0x4ec5580`, `0x4fafe50`, `0x501f480` | `grcGpuResource` / base resource object | `0x2472e50`, `0x22106e0` |
| `0x61e0350` | `0x4ec5430`, `0x4fafd60`, `0x5cab9b0` | `grcBuffer` (vertex/index/constant/structured buffer) | `0x56a6910`, `0x6b9a90` |
| `0x61e0360` | `0x4ec5390`, `0x4ec59e0`, `0x248b570`, `0x5861bc0`, etc. | Base reference-counted RHI handle | `0x6b9aa0`, `0x6b9a90` |
| `0x61e0370` | `0x325090` | `grcTexture` (Scarlett 1D/2D/3D/Cube texture) | `0x108790`, `0x1f76eb0` |
| `0x61e0498` / `0x61ecda0` | `0x4ec5570`, `0x4ec5540`, `0x501f390` | `grcTextureView` / resource view descriptor | `0x6b9ad0` / `0x43cc50`, `0x22106e0` |
| `0x61ecdb0` | `0x501f390` | Derived resource/view subobject | `0x5eb1f70`, `0x1f76eb0` |
| `0x61ecc80` / `0x61ecc90` | `0x24709c0` (`VTBL@0x678f788`) | `sga` device / display / frame controller (22+ virtual slots) | `0x2473380..0x2473680` (incl. `0x2473560` reset) |
| `0x61ecea0` | `0x2474970`, `0x2475320`, `0x5861bc0` | Render context / command stream interface | `0x2475320`, `0x22106e0` |
| `0x61ecfc0..0x61ed048` | `0x4e6b090`, `0x17f6cf0` | Display / pipeline / resource helper vtables | `0x657c10`, `0x2492110..0x24922a0` |

### 2.4 Resource Creation & Destruction
- **Buffers**: `0x4ec5430 -> 0x4ec54f0 -> 0x006dc20` (`buffer_create`):
  - Computes byte size `(word[rcx+0xC] & 0xFFF) * dword[rcx+8]` (aligned to 16 bytes for CB/structured flags `[rcx+0xE] & 7`).
  - Uses supplied backing at `init+0x10` or allocates backing via `0x2474690`. Ownership is recorded at `[buf+0x10]` bit `0x04`. When placement is requested, `ID3D12Device11::CreatePlacedResourceX1` (`+0x428` on `0x75DF048`) stores the resource at `[buf+0x20]`.
  - Usage zero can reach the ordinary placement path when the 1-based tracker slot at `buf+0x12` is in range. The actual post-call resource pointer establishes which branch completed.
  - If constant buffer (`bpl & 4`), creates CBV via `ID3D12Device::CreateConstantBufferView` (`+0x88`) or inline Xbox CBV descriptor (`[buf+0x38]`).
- **Textures**: `0x325090` (`grcTexture` ctor), `0x34beb0`, `0x131a270` -> `0x193de10` (`tex_create`, `1481` B):
  - **Path A (Pre-tiled / Streaming)**: When `[tex+0x44] & 0x10` is set, calls `0x0c4b010` + `0x0abfad0` to assemble a `D3D12_RESOURCE_DESC1`, allocates GPU memory via `XMemVirtualAlloc` (`0x2474690` / fallback) if needed, and places via `CreatePlacedResourceX1` (`+0x428`) with `InitialLayout = 6` (`D3D12_BARRIER_LAYOUT_SHADER_RESOURCE`).
  - **Path B (Dynamic / Staging / CPU-uploaded)**: Builds `D3D12_RESOURCE_DESC` via `0x4ecc940` -> `XGSuggestSwizzleMode` and layout (`0x51fbdd0 -> 0x0343e80`), allocates pool memory via `0x2474690`, and either swizzles initial CPU data via `0x16f7100` (`XGCreateTextureComputer`) + places resource OR creates committed resource via `ID3D12Device10::CreateCommittedResource3` (`+0x3F8`) when `[tex+0x44] & 8` is set.
- **Destruction**: `0x4fb0460` (`tex_dtor`) releases views, frees pool allocations (`0x4fb0540`, `VirtualFree` where owned).

### 2.5 Texture & Buffer Object Layouts (Verified Offsets)
- **`grcBuffer` (`this = rcx`)**:
  - `+0x08` (`u32`): element count
  - `+0x0C` (`u16`): `& 0xFFF` = element stride (bytes); higher bits = flags
  - `+0x0E` (`u16`): usage flags (`bit 2` = CBV/16B align, `bit 5`/`& 0x20004` -> `D3D12_RESOURCE_FLAGS`)
  - `+0x10` (`u16`): pool/ownership flags (`bits[1:0]`, `bits[4:3]` pool tier; `bit 2` = owns pool allocation)
  - `+0x12` (`u16`): 1-based state-tracker slot ID (into `[0x14A943AC0]`)
  - `+0x18` (`u64`): Guest CPU virtual address
  - `+0x20` (`ID3D12Resource*`): D3D12.X resource pointer
  - `+0x28`: view/SRV subobject pointer
  - `+0x38` (`u64`): Translated Guest GPU virtual address (or packed inline CBV descriptor)
- **`grcTexture` (`this = rsi`)**:
  - `+0x08..+0x20`: shared base fields (`+0x08` size/units `shr 10`, `+0x0E` usage, `+0x10` pool flags, `+0x12` tracker slot, `+0x18` CPU VA, `+0x20` `ID3D12Resource*`)
  - `+0x28`: view wrapper object (`0x4ec5540` / `0x501f530`)
  - `+0x30`: linked/parent handle pointer (3-bit tagged LSB!)
  - `+0x38` (`u16`): `Width` (`[texDesc+0x00]`)
  - `+0x3A` (`u16`): `Height` (`[texDesc+0x02]`)
  - `+0x3C` (`u16`): `DepthOrArraySize` (`[texDesc+0x04]`)
  - `+0x3E` (`u8`): `Dimension` (`[texDesc+0x06]`: `0`=1D, `1/2`=2D, `3`=3D)
  - `+0x3F` (`u8`): `DXGI_FORMAT` (`[texDesc+0x07]`)
  - `+0x40` (`u8`): element/format helper byte (`[texDesc+0x08]`)
  - `+0x41` (`u8`): MSAA / sample-table index (`[texDesc+0x09]`, indexed via `0x61EDB14`)
  - `+0x42` (`u8`): `MipLevels` (`[texDesc+0x0A]`; clamped in `0x325090` when trimmed)
  - `+0x43` (`u8`): layout/format flag (`[texDesc+0x0B]`, bit 0)
  - `+0x44` (`u8`): Scarlett creation mode (`[texDesc+0x0C]`: `0x10`=pre-tiled streaming, `0x08`=committed/dedicated)
  - `+0x45` (`u8`): bind flags (`[texDesc+0x0D]`: bit 0 = depth/stencil, bit 1 = RT/UAV, bit 6 = UAV/SRGB etc.)

### 2.6 Shader, Root Signature & Pipeline Creation
- **Root Signatures**: `0x0f9f650 -> 0x247fc40 -> 0x0fa09f0` (+ `0x55ac630`):
  - `0x0fa09f0` takes a `DXBC` blob, locates the `PRIV` (`0x56495250`) chunk starting with `0xDC, 0xE2`, checks its 32-bit hash in RB-tree `[0x75e7760]`, calls `D3D12SerializeVersionedRootSignature` (`0x55ac630`), and creates the root signature via `ID3D12Device::CreateRootSignature` (`+0x80`).
- **Graphics PSOs**: `0x2479760` (`pso_create`, `1961` B) builds a `0x2B0`-byte `D3D12_PIPELINE_STATE_STREAM` via `0x086f090`, hashes pipeline state (`0x3df830`), and calls `ID3D12Device2::CreatePipelineState` (`+0x2B0`). Variant/derived PSOs use `0x2479f40 -> ID3D12Device::CreateDerivedGraphicsPipelineStateX` (`+0x1B8`).
- **Compute PSOs**: `0x247fd30` checks pipeline library `[0x75DDB90]` (`0x2480050`), then calls `ID3D12Device::CreateComputePipelineStateX` (`+0x1F0`).
- **Shader Bytecode Unpacking (`0x086f8e0 -> 0x51189f0 -> 0x25d6a0`)**:
  - `0x086f8e0` extracts `[shader+0x08]` pointer & `[shader+0x20]` size (or variant `+0x10`/`+0x2C`), or streams from `[shader+0x38]`.
  - If bytecode starts with magic `0xDCE7` (`[+2] == 0x0D`, matching `SGD5` records in `victory-game/src/sgd5.rs`), `0x51189f0` decompresses via raw `zlib` `inflate` (`0x25d6a0`).
  - Inside unpacked Xbox DXBC/DXIL containers (corroborated in `victory-shader`): DXBC parts can contain `XDAT` prefix tables (`+0x18`) indexing `XBCH` (`zlib` -> `FSSM`), `xbop` compiler options, and `ACCC` (`FSPX` fidelity compute shaders).

### 2.7 Command Recording, State Tracking & Submission
- **Render Context (`0x47AC0`+ bytes)**: `0x5861b40` ctor; `0x0188430` opens/resets active command list (`0x2474be0 -> 0x2474cc0 -> CmdList6::ResetX +0x458`); `0x032520` (`draw_ctx_flush`, `6037` B) flushes topology, PSO, graphics root sig, IA vertex/index buffers, viewports/scissors, OM render targets, blend/stencil/depth-bounds, shading rate, sample mask; `0x032130` (`draw_root_bind`, `1005` B) binds graphics root tables/constants/SRVs/UAVs.
  The command-list acquire helper takes the embedded address `ctx + 0x12780` and publishes the list at `ctx + 0x127c8`. Its result is consumed through that field at both verified call sites. [Exact-build diagnostics](RAGE_RUNTIME_DIAGNOSTICS.md)
- **Draw & Dispatch Entry Points (`0x248ca90..0x248d500`, `0x31d50`, `0x31a00`)**:
  - Graphics draws (`0x248ce00..0x248d500`) flush `0x32520`/`0x32130` and invoke `DrawIndexedInstanced` (`+0x68`) or `ExecuteIndirect` (`+0x1E8`).
  - Nonindexed draws also use `[0x0bfa70, 0x0bffc9)`. The direct `DrawInstanced` call is at `0x0bff03` (list vtable `+0x60`). It reads the same `RenderCtx+0x127c8` command-list field and passes the requested vertex and instance counts, first vertex, and first instance zero.
  - Compute (`0x248c2a0`, `0x248c6b0`, `0x248ca90`, `0x248cbe0`, `0x248cd20`) bind compute root sig/PSO (`+0xC8`, `+0x108`, `+0x118`, `+0x138`, `+0x158`, `+0x168`) and invoke `ExecuteIndirect` / `Dispatch`.
- **Engine Barrier Tracker (`0x4dbce00`, 640 callers)**: Checks context tracking enable (`[ctx+0x1220C] == 1`) and resource slot `[res+0x12]` in global table `[0x14A943AC0]`, enqueueing transitions flushed via `0x4dbd6c0`/`0x4dbe690` (`ResourceBarrier` `+0xD0`, `ResourceBarrierX` `+0x460`, `Barrier` `+0x490`, plus `0x320e0`).
- **Async Queue Submit Thread (`0x2481e90`, `1987` B)**: Pulls 72-byte (`0x48`) packets from each `QueueWrapper` ring (`96` slots), batching up to `256` command lists for `CommandQueue::ExecuteCommandLists2X` (`+0x118`) and optional kickoff (`0x2482660`).

### 2.8 Synchronization & Fences
- `0x5a86180 -> 0x1d0b2b0` creates `ID3D12Fence` (`IID 0x61e0618`) wrapped inside each `QueueWrapper` (`+0x10` fence wrapper, `+0x30` monotonically incrementing fence counter).
- `0x2481e90` signals fences after packet batches via `ID3D12CommandQueue::Signal` (`+0x80`), synchronizes frame cadence with `ID3D12Device::WaitFrameEventX` (`+0x280`), and updates frame completion counters (`[wrapper+0x1BE8]`).

### 2.9 Descriptor Management
- `0x2478440` and `0x1e86440` allocate 5 descriptor heaps and a lock-free slot allocator (`0x006de60`).
- `0x501f530` creates SRVs either via inline Xbox descriptor programming (`0x4ecc800` calling `CreatePlacedRawShaderResourceViewX` `+0x230` + `clwb` cache-line writeback, or `CopyDescriptorsSimple` `+0xC0`) or standard `ID3D12Device::CreateShaderResourceView` (`0x164ee0` `+0x90`).
- `0x2490080` performs batch descriptor copies (`+0xB8` / `+0xC0`); `0x248d810` binds/tears down active descriptor heaps (`+0x100`).

### 2.10 Memory Allocation & Residency
- `0x1e6c110` allocates physical pages (`XMemVirtualAlloc`, `XMemAllocatePhysicalPages`, `XMemMapPhysicalPages`) and registers them with `ID3D12Device::RegisterPagePoolX` (`+0x250`).
- Main pool bounds globals:
  - `0x9E1DAC0`: base guest CPU virtual address
  - `0x9E1DAC8`: pool byte span
  - `0x9E1DAD0`: mapped guest GPU base virtual address
  - Observed translation in `0x006dc20`: `if (base <= cpuVa < base + span) gpuVa = (cpuVa - base) + gpuBase;` else identity.
- Sub-allocators `0x2474690` / `0x1086b0` allocate/free pool blocks by alignment (`128`-byte alignment when `(flags & 1)`) and pool tier (`bits[1:0]`).

### 2.11 Swap Chain & Presentation
- Front-end present prep (`0x2483f40 -> 0x2484180`, `0x0c9e5e0 -> 0x24846d0`) calibrates GPU timestamps via `CommandQueue::GetTimestampFrequency` (`+0x90`), constructs present plane descriptors, and pushes an opcode-`2` packet to the `0x2481e90` submit thread.
- `0x2481e90` populates `D3D12XBOX_PRESENT_PLANE_PARAMETERS` for `[r12+0x38]` planes (`[0x75E0E88]` primary backbuffer), waits on `WaitFrameEventX` (`+0x280`), and presents via `CommandQueue::PresentX` (`+0x100`).

### 2.12 Xbox-Specific GPU Resource Layouts
- Uses `xg_xs.h` `XG_SWIZZLE_MODE` (`LINEAR`, `256B_*`, `4KB_*`, `64KB_*`, `_T`/`_X` RDNA2 modes), `XGSuggestSwizzleMode` (`0x0c4b030`, `0x4ecc940`), and `XGCreateTextureComputer` (`0x16f7100`, `0x5121980`).
- **Critical hardware difference vs PC D3D12**:
  - RDNA2 stores the **mip tail at offset 0** and **mip 0 last** (`XG_MIPLEVEL_LAYOUT`), allowing streamed textures to back only `[first_mip .. mips)` inside a reserved address range.
  - Depth-stencil textures store depth and stencil as **two separate planes** (`XG_PLANE_LAYOUT`).
  - Dynamic/CPU-uploaded textures run `0x16f7100` (`IXGTextureAddressComputer::CopyIntoSubresource`) on CPU before placement, which disappears completely if replaced at `grcTexture` creation!

---

## 3. Classification: Engine Common vs Scarlett Backend vs Replacement Strategy

| Layer | Examples | Ownership & Replacement Plan |
|---|---|---|
| **Common RAGE Engine** | World/scene traversal, `grcTexture` / `grcBuffer` logical descriptions (`[+0x38..0x45]`), barrier tracker IDs (`[+0x12]` -> `0x14A943AC0`), `.sgd5` shader archive management, `ExecuteIndirect`/render-pass structure | **Preserve intact**. Adapt its descriptor structs and calls at clean C/C++ hook boundaries. |
| **Scarlett D3D12.X Backend** | `0x2478440`, `0x248b570`, `0x1e6c110`, `0x1e86440`, `0x006dc20`, `0x193de10`, `0x16f7100`, `0x4ecc800`, `0x0fa09f0`, `0x2479760`, `0x247fd30`, `0x086f090`, `0x032520`, `0x032130`, `0x248c2a0`, `0x248c6b0`, `0x248ce00..0x248d500`, `0x4dbce00`, `0x2481e90`, `0x2483f40..0x24846d0` | **Replace at subsystem level** via Project 6 ABI adapter -> `project6::rhi::Device`. |
| **External Middleware / DLLs** | `XboxBvhBuilder.dll` (Offline/CPU BVH stats), `amd_fidelityfx_loader_xbox.dll` (FSR/FFX), `Bink2Scarlett.dll` (video decode), `GameInput.dll`, `XCRDAPI.dll` | Keep separate adapters/stubs (`p6_pe_import_inventory` tracks all IAT slots). |

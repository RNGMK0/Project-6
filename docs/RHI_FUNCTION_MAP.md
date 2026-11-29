# RHI Function & Vtable Map (`game_scarlett_master.exe`)

**Target Build**: `game_scarlett_master.exe` (`ImageBase = 0x140000000`, `TimeDateStamp = 0x6af783d4`, SHA-256 `E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993`, BLAKE3 `b99f876b74d4a77f03af5f878223b27bd647b5c35a79d5decd9f716504239e93`).  
All RVAs are relative to `0x140000000`. Calling convention is Microsoft x64 (`rcx, rdx, r8, r9`, stack args).

**Confidence Legend**:
- **Verified (Disasm)**: Directly disassembled (`dumpbin /DISASM`), `.pdata` bounds checked, and COM vtable offsets verified against GDKX `261000` `d3d12_xs.h` / `xg_xs.h`.
- **High (Xref)**: `.pdata` bounds + callers/callees/indirect call slots verified; full body not yet traced instruction-by-instruction.

---

## 1. Initialization, Reset & Shutdown

| RVA Range | Size | Inferred Role | Signature / Calling Convention | Key Dependencies & COM Slots | Confidence | Evidence |
|---|---|---|---|---|---|---|
| `0x19f4df0..0x19f5297` | 1191 B | `sga_subsystem_init` | `bool __fastcall (void* config)` | Calls `0x1f76810`, `0x24781d0`, `0x2478440`, `0x2479690`, `0x0b5a5d0`, `0x5c4ceb0`; called by `0x5804360` | **Verified (Disasm)** | Direct callgraph to device init + PSO warm + GPU pool init |
| `0x24781d0..0x2478434` | 612 B | `sga_pre_init_tables` | `void __fastcall ()` | Initializes global descriptors `0x75E7F80..0x75E86F0` guarded by `0x75E8EC0` via `0x6993d0` | **Verified (Disasm)** | Guarded table ctor sequence |
| `0x2478440..0x2479682` | 4674 B | `sga_device_init` | `bool __fastcall ()` | `RegisterClassExA`/`CreateWindowExA` (`"sgaWindowClass"`), `D3D12XboxCreateDevice` -> `0x75DF048` (12 globals), `CreateCommandQueue` (`+0x40`), `CreateCommandQueueX` (`+0x180`), `CreateCommandListX` (`+0x248`), `ScheduleFrameEventX` (`+0x278`), `CreateCommandSignature` (`+0x148`), `0x5c5ff00->0x1e86440`, `0x5a86180`, `XboxBvhBuilder` (`0x75DF0A8`) | **Verified (Disasm)** | Complete 798-line disasm inspected; matches every GDKX slot |
| `0x2479690..0x2479752` | 194 B | `sga_post_init` | `void __fastcall ()` | Initializes display/global fields `0x98d26e0..0x98d2728`, `0x75ddb98` | **High (Xref)** | Called directly after `0x2478440` in `0x19f4df0` |
| `0x248b570..0x248be46` | 2262 B | `sga_renderer_shutdown` | `void __fastcall ()` | `XboxBvhBuilder::~XboxBvhBuilder`, `PresentX(0,0,0)` on `0x8759FF8` (`+0x100`), tears down caches `0x75E7360/70`, queues `0x75E6F00`, `0x2482c70`, `VirtualFree`; called by `0x2497a90` | **Verified (Disasm)** | Disasm verified; tears down every global created in `0x2478440` |
| `0x2473560..0x247364c` | 236 B | `sga_renderer_reset` | `void __fastcall (void* this)` | In vtable `0x61ecd10`; calls `0x2473690` teardown, `0x2473850` rebuild, `VirtualFree` | **High (Xref)** | Referenced in `0x61ecd10`; calls `0x2473690`/`0x2473850` |
| `0x2473690..0x247384b` | 443 B | `sga_targets_teardown` | `void __fastcall ()` | Calls `0x4fb0460` (`tex_dtor`) across backbuffer/render-target slots | **High (Xref)** | Called by `0x2473560` |
| `0x2473850..0x2473e19` | 1481 B | `sga_targets_rebuild` | `void __fastcall ()` | Rebuilds targets and views via `0x501f530` | **High (Xref)** | Called by `0x2473560` and `0x3239250` |

---

## 2. Memory Pools, Page Mapping & Resource Allocators

| RVA Range | Size | Inferred Role | Signature / Calling Convention | Key Dependencies & COM Slots | Confidence | Evidence |
|---|---|---|---|---|---|---|
| `0x1e6c110..0x1e6c4c7` | 951 B | `sga_gpu_page_pool_init` | `bool __fastcall ()` | `XMemVirtualAlloc`, `XMemAllocatePhysicalPages`, `XMemMapPhysicalPages`, `ID3D12Device::RegisterPagePoolX` (`+0x250`), populates `[0x9E1DAC0/C8/D0]` (`cpuBase/span/gpuBase`); called by `0x5c4ceb0` | **Verified (Disasm)** | Disasm + IAT calls verified |
| `0x1e86440..0x1e868f0` | 1200 B | `sga_desc_and_ring_init` | `bool __fastcall (...)` | `XMemVirtualAlloc`, `XMemAllocatePhysicalPages`, `XMemMapPhysicalPages`, `ID3D12Device11::CreatePlacedResourceX1` (`+0x428`); called by `0x5c5ff00` | **Verified (Disasm)** | Disasm + IAT calls verified |
| `0x2474690..0x24746ff` | ~112 B (`NO-PDATA`) | `sga_pool_alloc` | `void* __fastcall (uint8 poolType, uint8 subPool, size_t size, size_t align)` | Aligns `size`/`align` to 128B if `poolType & 1`; tail-calls `0x221ad20` (if `subPool <= 1`) or `0x4fc99c0` heap allocator (`0x24746d0`) | **Verified (Disasm)** | Direct disasm of `0x2474690..0x24746f9` |
| `0x01086b0` | helper | `sga_pool_free` | `void __fastcall (uint8 poolBits, void* ptr)` | Called on failure paths in `0x006dc20` (`buffer_create`) | **High (Xref)** | Symmetric free for `0x2474690` |
| `0x55ac2b0..0x55ac5c0` | ~780 B | `sga_resource_needs_placement_check` | `bool __fastcall (const grcGpuResource* res)` | Checks flags to decide whether to call `CreatePlacedResourceX1` (`+0x428`) | **High (Xref)** | Gated in `0x006dc20` line 78 |

---

## 3. Buffers, Textures & Resource Views

| RVA Range | Size | Inferred Role | Signature / Calling Convention | Key Dependencies & COM Slots | Confidence | Evidence |
|---|---|---|---|---|---|---|
| `0x4ec5580..0x4ec5615` | 149 B | `grcGpuResource_ctor` | `void* __fastcall (void* this)` | Sets vtable `0x61e0340` | **Verified (Disasm)** | Vtable xref `0x4ec5589 -> 0x61e0340` |
| `0x4ec5430..0x4ec54e9` | 185 B | `grcBuffer_ctor` | `void* __fastcall (void* this, ...)` | Sets vtable `0x61e0350`; calls `0x4ec54f0 -> 0x006dc20` | **Verified (Disasm)** | Direct disasm + xref `0x4ec543e` |
| `0x006dc20..0x006de5e` | 574 B | `sga_buffer_create` | `bool __fastcall (grcBuffer* buf, const InitData* init)` | Computes size, allocates via `0x2474690`, translates `0x9E1DAC0..0x9E1DAD0`, `CreatePlacedResourceX1` (`+0x428` -> `[buf+0x20]`), optional CBV via `CreateConstantBufferView` (`+0x88`) or inline 16B descriptor at `[buf+0x38]` | **Verified (Disasm)** | Full 181-line disasm verified |
| `0x0325090..0x032526b` | 475 B | `grcTexture_ctor` | `void* __fastcall (grcTexture* tex, const InitData* init, ...)` | Sets vtable `0x61e0370`; clamps resident mip count `[rsi+0x42]`, calls `0x193de10`, constructs `[rsi+0x28]` view (`0x4ec5540`), calls `0x501f530` | **Verified (Disasm)** | Disasm inspected across `steps/182` |
| `0x034beb0..0x034c146` | 662 B | `grcTexture_create_or_replace` | RAX carries the object pointer or null | Calls `0x501f390`, `0x164db0`, `0x193de10`, `0x501f530`; cleans up and clears the result when AL from texture creation is false | **Verified (Disasm)** | Pinned image control flow and return paths |
| `0x131a270..0x131a2b7` | 71 B | `grcGpuResource_dispatch_create` | `bool __fastcall (void* res, ...)` | Switches on `word [rcx+0x10] & 0x1F80`: `0x980 -> 0x193de10` (`tex_create`), else `0x4ec54f0` (`buffer_create`) | **Verified (Disasm)** | Disasm inspected across `steps/182` |
| `0x193de10..0x193e3d9` | 1481 B | `sga_texture_create` | RCX is the texture, RDX is the nullable initializer, and callers test AL | Placed streaming (`[+0x44]&0x10`) uses supplied backing with `CreatePlacedResourceX1`; optional `XMemVirtualAlloc` belongs to an ordinary placement subcase. Dynamic (`[+0x44]&8`) calls `CreateCommittedResource3`. Borrowed branches can return success with an existing resource or backing only. | **Verified (Disasm)** | Pinned image branch and result analysis |
| `0x4fb0460..0x4fb0537` | 215 B | `grcTexture_dtor_cleanup` | `void __fastcall (grcTexture* tex)` | Calls `0x4fb0540`, `0x4ecc8f0`, `0x4fd2940`, `VirtualFree` | **High (Xref)** | Called from 5 destructors/resets |
| `0x4ecc940..0x4eccd52` | 1042 B | `sga_texdesc_to_d3d12` | `void __fastcall (D3D12_RESOURCE_DESC* out, const uint8* texDesc, uint32 flags)` | Reads `texDesc+0x00..0x0D` (`tex+0x38..0x45`), aligns BC dims `(w+3)&~3`, resolves sample count (`0x61EDB14`), sets `ALLOW_DEPTH_STENCIL`/`ALLOW_RT`/`ALLOW_UAV`, calls `xg_xs.dll!XGSuggestSwizzleMode` | **Verified (Disasm)** | Disasm lines 1-100 inspected |
| `0x16f7100..0x16f724f` | 335 B | `sga_cpu_tile_subresources` | `void __fastcall (void* dst, const void* src, const TexDesc* d, const D3D12_RESOURCE_DESC* d3d)` | Calls `xg_xs.dll!XGCreateTextureComputer`, loops slices/mips calling `IXGTextureAddressComputer::CopyIntoSubresource` (`+0x40`), then `Release` (`+0x08`) | **Verified (Disasm)** | Full disasm verified |
| `0x0164db0..0x0164ed3` | 291 B | `sga_tex_init_descriptor` | `void __fastcall (grcTexture* tex, const TexDesc* d, ...)` | Copies `texDesc` (`0x38..0x45`), computes layout metrics via `0x51fbd80` and `0x0320090` | **Verified (Disasm)** | Full disasm verified |
| `0x501f390..0x501f46d` | 221 B | `grcTextureView_ctor` | `void* __fastcall (void* view, ...)` | Sets vtables `0x61ecdb0` / `0x61ecda0` | **High (Xref)** | Called by `0x34beb0` |
| `0x501f530..0x501f900` | 976 B | `sga_srv_create` | `bool __fastcall (void* view, grcTexture* tex, const SrvParams* p)` | Allocates descriptor slot (`0x006de60`), calls `ID3D12Resource::GetDesc` (`+0x50`), falls back to `0x164ee0` (`CreateSRV` `+0x90`) or writes inline via `0x4ecc800` (`CreatePlacedRawSRVX` `+0x230` + `clwb`) | **Verified (Disasm)** | Full disasm verified |
| `0x0164ee0..0x0164f0b` | 43 B | `sga_d3d12_create_srv` | `void __fastcall (ID3D12Resource* r, const D3D12_SHADER_RESOURCE_VIEW_DESC* d, D3D12_CPU_DESCRIPTOR_HANDLE h)` | Calls `[0x8759D00]->CreateShaderResourceView` (`+0x90`) + cache flush `0x4ecc830` (`clwb`) | **Verified (Disasm)** | Full disasm verified |

---

## 4. Shaders, Root Signatures & Pipeline State Objects

| RVA Range | Size | Inferred Role | Signature / Calling Convention | Key Dependencies & COM Slots | Confidence | Evidence |
|---|---|---|---|---|---|---|
| `0x0fa09f0..0x0fa0e4d` | 1117 B | `sga_rootsig_load_from_dxbc` | `HRESULT __fastcall (uint32 flags, const void* dxbc, ID3D12RootSignature** out)` | Validates `'DXBC'`, scans for `'PRIV'` chunk with bytes `0xDC, 0xE2`, caches by hash in `[0x75e7760]`, calls `0x55ac630` + `CreateRootSignature` (`+0x80`) | **Verified (Disasm)** | Full disasm verified; sets vtable `0x61e06c8` on helper |
| `0x0f9f650..0x0f9fbbf` | 1391 B | `sga_pipeline_tables_init` | `void __fastcall (...)` | Calls `0x0fa09f0`, `0x247fc40` (`D3D12SerializeVersionedRootSignature`), `0x247fd30` | **High (Xref)** | Called by `0x247cfb0` |
| `0x2479760..0x2479f09` | 1961 B | `sga_graphics_pso_create` | `void __fastcall (PsoDesc* pso)` | Calls `0x086f090` to populate `0x2B0`-byte stream desc, calls `ID3D12Device2::CreatePipelineState` (`+0x2B0`) on `0x75DF000` -> `[pso+0x38]` | **Verified (Disasm)** | Full disasm verified |
| `0x086f090..0x086f8da` | 2122 B | `sga_build_graphics_pso_stream` | `void __fastcall (void* streamOut, PsoDesc* src, void* scratch)` | Emits `D3D12_PIPELINE_STATE_SUBOBJECT_TYPE` records (`ROOT_SIG=0`, `VS=1`, `PS=2`, `DS=3`, `HS=4`, `GS=5`, `BLEND=8`, `SAMPLE_MASK=9`, `RAST=0xA`, `DS1=0x15`, `IB_CUT=0x11`, `TOPO=0xC`, `RTV_FMTS=0xE`, `DSV_FMT=0xF`, `SAMPLE_DESC=0x10`) | **Verified (Disasm)** | Verified every subobject offset & ID in disasm |
| `0x086f8e0..0x086fa6a` | 394 B | `sga_unpack_shader_bytecode` | `void __fastcall (D3D12_SHADER_BYTECODE* out, ShaderObj* sh, void** scratch, bool variant)` | Reads `[sh+0x08]`/`+0x20` (or `+0x10`/`+0x2C`), decompresses `0xDCE7` headers via `0x51189f0` (`0x25d6a0` zlib inflate) | **Verified (Disasm)** | Disasm verified; `0xDCE7` matches `SGD5` container |
| `0x51189f0..0x5118b00` | ~272 B | `sga_shader_decompress_dce7` | `void __fastcall (const void* src, void* dst)` | Checks `[src+2] == 0x0D` -> allocates `0x2D30` inflate workspace and calls `0x025d6a0` (zlib `inflate`); `[src+2] == 3` -> `memcpy` | **Verified (Disasm)** | Full disasm verified |
| `0x2479f40..0x247a5f1` | 1713 B | `sga_derived_pso_create` | `bool __fastcall (...)` | Calls `ID3D12Device::CreateDerivedGraphicsPipelineStateX` (`+0x1B8`) | **Verified (Disasm)** | Disasm + COM slot verified |
| `0x247fd30..0x248004b` | 795 B | `sga_compute_pso_create` | `bool __fastcall (ComputePso* cpso)` | Checks pipeline library `[0x75DDB90]` (`0x2480050`), falls back to `ID3D12Device::CreateComputePipelineStateX` (`+0x1F0`) -> `[cpso+0x120]` | **Verified (Disasm)** | Disasm verified |
| `0x0b5a5d0..0x0b5adb4` | 2020 B | `sga_pso_prewarm` | `void __fastcall (...)` | Pre-compiles pipeline subsets; called by `0x19f4df0` and `0x032520` | **High (Xref)** | 9 callers incl. init & draw flush |

---

## 5. Command Lists, State Tracking, Draw/Dispatch, Submit & Present

| RVA Range | Size | Inferred Role | Signature / Calling Convention | Key Dependencies & COM Slots | Confidence | Evidence |
|---|---|---|---|---|---|---|
| `0x5861b40..0x5861b98` | 88 B | `sga_render_context_ctor` | `void* __fastcall (void* ctx)` | Initializes `0x47AC0`-byte render context (`0x5861ba0`, `0x5861bc0`) | **High (Xref)** | Disasm summary verified |
| `0x0188430..0x018857d` | 333 B | `sga_ctx_acquire_cmdlist` | RCX points to the embedded pool at `RenderCtx + 0x12780`; return declaration unknown | Acquires a pooled list and publishes it at `RenderCtx + 0x127c8` | **Verified at two call sites** | Calls at `0x3254f` and `0x32163`; the observed tail chain leaves a dirty-state mask in RAX |
| `0x0032520..0x0033cb5` | 6037 B | `sga_draw_ctx_flush` | `void __fastcall (RenderCtx* ctx, ...)` | Flushes PSO (`+0xC8`), Gfx RootSig (`+0x110`), Topo (`+0xA0`), VP/Scissor (`+0xA8`/`+0xB0`), Blend/Stencil/Bounds (`+0xB8`/`+0xC0`/`+0x230`), IA VB/IB (`+0x178`/`+0x180`), OM RTs (`+0x190`), ShadingRate (`+0x3F0`), SampleMask (`+0x470`), ForceZ (`+0x258`), calls `0x032130` | **Verified (Disasm)** | All 14 COM slots matched against GDKX `CommandList8` |
| `0x0032130..0x003251d` | 1005 B | `sga_draw_root_args_bind` | `void __fastcall (RenderCtx* ctx, ...)` | Calls `SetGraphicsRootDescriptorTable` (`+0x120`), `SetGraphicsRoot32BitConstants` (`+0x140`), `SetGraphicsRootSRV` (`+0x160`), `SetGraphicsRootUAV` (`+0x170`) | **Verified (Disasm)** | All 4 COM slots matched |
| `0x248ca90..0x248cd20` | 3 functions | `sga_compute_dispatch_entry` | `void __fastcall (RenderCtx* ctx, ...)` | Uses `0x248c2a0` / `0x248c6b0` (`SetPipelineState` `+0xC8`, `SetComputeRootSignature` `+0x108`, tables `+0x118`, constants `+0x138`, SRV/UAV `+0x158`/`+0x168`) and `ExecuteIndirect` (`+0x1E8`) | **High (Xref)** | Direct scan of `248c200..248d800` |
| `0x248ce00..0x248d500` | 5 functions | `sga_graphics_draw_entry` | `void __fastcall (RenderCtx* ctx, ...)` | Calls `0x032520` + `0x032130`, emits `DrawIndexedInstanced` (`+0x68` in `0x248ce00`) and `ExecuteIndirect` (`+0x1E8` in `0x248d000..0x248d500`) | **High (Xref)** | Direct caller analysis + COM slot scan |
| `0x4dbce00..0x4dbd6b5` | 2229 B | `sga_barrier_request` | `void __fastcall (RenderCtx* ctx, ..., grcResource* res, ..., uint16 targetState)` | **640 callers**. Checks `[ctx+0x1220C] == 1` & `[0x14A943AC0][res+0x12]`, updates state and queues barrier flushed by `0x4dbd6c0`/`0x4dbe690` | **Verified (Disasm)** | Direct disasm + 640-caller trace |
| `0x2481e90..0x2482653` | 1987 B | `sga_gpu_submit_thread` | `uint32 __stdcall (QueueWrapper* q)` | Drains `96`-slot ring of `72`B packets: op `0` batches up to 256 CLs via `ExecuteCommandLists2X` (`+0x118`); op `2` calls `WaitFrameEventX` (`+0x280`) + `PresentX` (`+0x100`); signals fence via `Signal` (`+0x80`) | **Verified (Disasm)** | Full 540-line disasm verified |
| `0x2483f40..0x248417b`, `0x2484180..0x2484321`, `0x24846d0..0x2484a6a` | 3 functions | `sga_present_prepare` | `void __fastcall (...)` | Calibrates clock (`GetTimestampFrequency` `+0x90`), constructs present planes, schedules opcode-2 submission packet | **Verified (Disasm)** | Direct disasm of `0x2484180` & `0x24846d0` |
| `0x5a86180..0x5a86244` | 196 B | `sga_queue_wrapper_init` | `bool __fastcall (QueueWrapper* w, ID3D12CommandQueue* q, bool flag)` | Calls `0x1d0b2b0` (`CreateFence` `IID 0x61e0618`), sets `[w]=q`, `[w+0x10]=fence`, `[w+0x30]=1`, init lock-free ring state at `+0x5040` | **Verified (Disasm)** | Full disasm verified |
| `0x2490080..0x24900fe` | 126 B | `sga_gpu_suspend_resume` | `void __fastcall ()` | Calls `SuspendX` (`+0xB8`), `ResumeX` (`+0xC0`), `ScheduleFrameEventX` (`+0x278`) | **Verified (Disasm)** | Full disasm verified |

---

## 6. Verified Binary Layouts (`game_scarlett_master.exe` Disassembly)

- **`grcBuffer` (`0x006dc20`)**:
  - `+0x08` (`u32`): element count.
  - `+0x0C` (`u16 & 0x0FFF`): structure stride. `0x4ec5bb0` puts this value
    into the buffer SRV's `StructureByteStride`, and `0x6ebb77` derives its
    element count by dividing the byte extent by the same stride.
  - `+0x0E` (`u16`): `flags` (`(flags & 7) != 0` aligns size up to 16 B)
  - `+0x10` (`u8`): pool (`bits 1:0`), subpool (`bits 4:3`), owned (`bit 2`)
  - `+0x20` (`ID3D12Resource*`), `+0x38` (16 B inline descriptor slot)
- **`grcTexture` (`0x164db0`, `0x193de10`, `0x4ecc940`)**:
  - `+0x38..+0x45` (`14 B`): `u16 width`, `u16 height`, `u16 depth_or_array`, `u8 dimension` (`2`=2D, `3`=3D), `u8 dxgi_format`, `+0x40` layout metric, `u8 sample_mode_index` (`0x61EDB14`), `u8 mip_levels`, `u8 view_flags`, `u8 residency_flags` (`0x10`=placed streaming, `0x08`=dynamic committed), `u8 usage_flags` (`1`=DSV, `2`=UAV)
- **`RenderCtx` (`0x0032520`)**:
  - Draw calls at `0x248cf0c` and `0x248cf36` pass the context in RCX and the dirty-bit mask in RDX. The root binder reads descriptor base RVA `0x75e73b0`. The state tracker uses slot bound `0xa943ab8` and table `0xa943ac0`.
  - `+0x12320` (`xmm`): shader bundle key; `+0x12328`: `PsoEffectGroup*` (`+0x80` -> root signature); `+0x12330` / `+0x123B0`: active / cached `GraphicsPso*` (`pso+0x38` -> `ID3D12PipelineState*`); `+0x1237D` / `+0x123FD`: topology; `+0x12380` / `+0x12400`: shading rate; `+0x12410`: 9 B state key; `+0x126E2`: async compile wait flag; `+0x12780` / `+0x127C8`: command list pool / open `ID3D12GraphicsCommandList*`
- **DXBC `PRIV` Compact Root Signature (`0x0fa09f0`, `0x55ac630`)**:
  - `PRIV` payload `+0x00..0x01`: magic `0xDC, 0xE2`; `+0x02`: `u8 num_parameters`; `+0x03..0x04`: `u16 flags` (`dword [part+0x0B]` used as RB-tree cache key in `[0x75E7760]`); `+0x07`: `u8 num_static_samplers`; `+0x08..`: packed root parameters followed by nibble-packed 52-byte `D3D12_STATIC_SAMPLER_DESC` entries
- **`0xDCE7` Runtime Shader Header (`0x086f8e0`, `0x51189f0`)**:
  - `+0x00..0x01`: `0xDCE7` LE; `+0x02`: mode (`0x0D` = raw RFC 1951 deflate via `0x025d6a0`, `0x03` = uncompressed memcpy); `+0x04`: `u32 total_packed_bytes` (`deflate_len = n - 12`); `+0x08`: `u32 unpacked_bytes`; `+0x0C..`: payload -> `D3D12_SHADER_BYTECODE { pShaderBytecode, unpacked_bytes }`

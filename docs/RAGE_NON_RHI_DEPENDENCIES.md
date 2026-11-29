# Project 6 — Non-RHI Xbox Scarlett Dependencies in `game_scarlett_master.exe`

While replacing `d3d12_xs.dll`, `xg_xs.dll`, and the GPU uses of `xmem.dll` at the RAGE `sga`/`grc` subsystem boundaries removes Xbox rendering hardware dependencies, `game_scarlett_master.exe` also statically imports non-rendering Xbox Scarlett OS and middleware DLLs from `PE` Import Directory (`p6_pe_import_inventory` verified). Replacing rendering alone will not allow stock Windows `LoadLibrary` / OS loader to initialize the executable until these non-RHI imports are either shimmed, redirected to native Windows libraries, or handled inside Project 6's opt-in runtime host.

---

## 1. Verified Non-RHI Console & Middleware Imports

| Imported DLL | Export Count | Key Verified Symbols / IAT Slots | Subsystem Role & Call Evidence | Windows Native Disposition |
|---|---|---|---|---|
| `XCRDAPI.dll` | 1 | `DStorageGetFactory` (`0x6793fb8`, stub `0x145F3FF80`, caller `0x141d8e4d0`) | Initializes `IDStorageFactoryX` (`0x1478F5E78`) and calls `[vtable+0x40]` (`SetStagingBufferSize(0x2000000)` = 32 MiB) | **Adapt / Redirect** to Windows DirectStorage (`dstorage.dll` / `dstoragecore.dll`) or Project 6 async file-to-copy-queue reader |
| `amd_fidelityfx_loader_xbox.dll` | 4 | `ffxCreateContext`, `ffxDestroyContext`, `ffxDispatch`, `ffxQuery` (`0x6793fc8..0x6793fe0`, caller `0x1428ef1d0`) | Xbox FSR upscaling context creation (`[0x148759D00]` `ID3D12Device`) & dispatch | **Adapt at Upscaler Hook** (route to native PC FidelityFX SDK / NVIDIA Streamline DLSS-SR / Reflex via clean upscaler extension point) |
| `XboxBvhBuilder.dll` | 7 | `XboxBvhBuilder::BuildRaytracingAccelerationStructureBatched2X`, `Rehydrate...`, `Copy...`, `GetPrebuildInfo`, `Set64BitMortonCodes` (`0x6793f78..0x6793fa8`) | Scarlett RDNA2 hardware BVH packing / rehydration | **Adapt / Bypass** (map to standard `ID3D12GraphicsCommandList4::BuildRaytracingAccelerationStructure` or disable RTGI/RTR reflections initially) |
| `AcpHal.dll` | 9 | `AcpHalCreate`, `AcpHalAllocateShapeContexts`, `ApuAlloc`, `ApuCreateHeap`, `ApuMapApuAddress`, `ApuMapVirtualAddress`, ... (`0x6794170..0x67941b0`) | Xbox Hardware Audio Co-Processor (ACP / XMA shape contexts) | **Shim / Stub Initially** (needs XAudio2/WASAPI mixer bridge later; non-fatal stub lets renderer bring-up run) |
| `xapu.dll` | 5 | `XApuConnect`, `XApuDisconnect`, `XApuEnqueueCommand`, `XApuDequeueResult`, `XApuGetResultCount` (`0x6794140..0x6794160`) | Xbox APU hardware audio command ring | **Shim / Stub Initially** (silent audio queue completion stub until audio port) |
| `chad.dll` | 5 | `XDspActivate`, `XDspDeactivate`, `XDspConnectWithMaximumStreamLimit`, `XDspDisconnect`, `XDspSubmitCommand` (`0x6793f30..0x6793f50`) | Xbox hardware DSP spatial/compression commands | **Shim / Stub Initially** |
| `Bink2Scarlett.dll` | 23 | `BinkOpenWithOptions`, `BinkDoFrame`, `BinkDoFrameAsyncMulti`, `BinkRegisterFrameBuffers`, `BinkSetMemory`, ... (`0x67941c0..0x6794270`) | Pre-rendered video playback (FMVs / UI backgrounds) | **Swap / Stub** (`bink2w64.dll` Windows ABI wrapper or null-frame decoder stub so boot sequences never stall) |
| `GameInput.dll` | 1 | `#1` (ordinal import `0x6793f10`, stub `0x145F3FED0`) | Xbox GDK `GameInputCreate` controller/keyboard input | **Native Windows `GameInput.dll`** or XInput/Win32 keyboard shim |
| `api-ms-win-core-psm-appnotify-l1-1-{0,1}.dll` | 4 | `RegisterAppStateChangeNotification`, `RegisterAppConstrainedChangeNotification`, `Unregister...` (`0x6793b38..0x6793b58`) | Xbox Process State Management suspend/constrain callbacks | **Shim** (always active / foreground PC window semantics) |
| `libHttpClient.GDK.dll` | 35 | `HCInitialize`, `HCHttpCallCreate`, `HCHttpCallPerformAsync`, ... (`0x6793ff0..0x6794118`) | GDK HTTP client (Social Club / telemetry) | **Offline Shim / WinHTTP Bridge** (return clean offline/timeout codes in authorized offline bring-up environment) |
| `XCurl.dll` | imported | Xbox GDK libcurl wrapper (reported by `p6_pe_import_inventory`) | Network HTTP transport | **Offline Shim / Stub** in authorized offline bring-up |

---

## 2. XMem Native Adaptation Status

`ScarlettRhiBridge` serves the RAGE unified-memory entry points that have a native host path through
`project6::rhi::Device`'s placed-heap suballocator, bounded staging ring, residency controller and
`trim_vram_to_budget` (`xmem_*` in [scarlett_rhi_adapter.hpp](../include/project6/scarlett_rhi_adapter.hpp),
design and measurements in [MEMORY_ARCHITECTURE.md](MEMORY_ARCHITECTURE.md) §4):

| `xmem.dll` export | Status | Native backing |
|---|---|---|
| `XMemVirtualAlloc` / `XMemVirtualFree` | **Adapted** | Guest-VA reservation on 4 KiB pages, overlap/alignment checked; a null base is served from the configured guest arena, or rejected explicitly when no arena exists |
| `XMemAllocatePhysicalPages` / `XMemFreePhysicalPages` | **Adapted** | 64 KiB placed device pages from `HeapSuballocator` chunks, zero-filled via the staging ring |
| `XMemMapPhysicalPages` / `XMemUnmapPhysicalPages` | **Adapted** | 64 KiB mapping table into committed pools, validated against reservations |
| CPU writes/reads behind the UMA pointer | **Adapted** | `UPLOAD` staging ring on the COPY queue with `Queue::Wait` fences; READBACK for reads |
| Page-lock helpers used around submission | **Adapted** | `MakeResident` promotion plus residency pinning so budget trim cannot evict a locked heap chunk |
| `XMemGetWorkingSetStatistics` | **Adapted** | Live DXGI budget/usage plus ring, heap, residency, staging and page counters in bytes |
| `XMemMapPhysicalPagesScatter` | **Adapted** | One page-table entry per committed 64 KiB run, tiled from any pools into a single reserved range; no copy and no second heap |
| `XMemIsToolsMemAvailable` / `XMemTransferMemory` | **Adapted, opt-in** | Devkit tools RAM modeled by the explicitly configured `xmem_tools_working_set_bytes`; retail default reports unavailable and rejects transfers, a configured set moves at most the verified `<= 16 MiB` block through the bounded staging ring |
| `XMemAlloc` / `XMemFree` / `XMemAllocDefault` / `FreeDefault` | **Adapted, opt-in** | CRT-style aligned allocation carved from the configured guest arena, committed through the same suballocator and mapped in the same page table; `XMemAllocDefault`/`FreeDefault` remain CRT hook slots with no direct `.text` call sites |
| `XMemGetWorkingSetStatistics` tools fields | **Adapted** | Tools availability/size, tools transferred bytes and CRT allocation counters reported from the real configured buffer and page table |

Unsupported shapes raise explicit errors (`std::invalid_argument` / `std::logic_error`) so a missing
native path is observable at the call site instead of silently returning a fabricated address,
zeroed statistics or fake success.

## 3. Boundary Implications for Project 6

1. **RHI Isolation Preserved**: `include/project6/` and `src/` remain strictly portable C++ / Windows D3D12—zero `AcpHal`, `chad`, `xapu`, `GameInput`, `XMem`, or `D3D12Xbox` types ever enter the core RHI.
2. **Offline Runtime Harness Scope**: Project 6's `project6_scarlett_abi` and opt-in `project6_scarlett_runtime` integration module operate in two clean modes:
   - **Synthetic & Trace Replay Mode (default testable path)**: Exercises `ScarlettRhiBridge` + `RenderCtx` dispatch directly from verified layouts without loading proprietary binaries at test time.
   - **Live Opt-In PE/IAT Detour Registry**: Binds RVA-locked detours (`TimeDateStamp = 0x6af783d4`, strict SHA-256 verified) only inside an authorized offline environment, keeping the original `game_scarlett_master.exe` untouched on disk.
3. **DRM / Licensing Respect**: Project 6 does not patch, strip, or bypass licensing/DRM or online authentication checks; only offline non-graphics OS/middleware shims required for legitimate local initialization belong in the compatibility inventory.

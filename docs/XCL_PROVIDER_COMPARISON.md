# Pinned XCL provider comparison

The local title SHA-256 matched
`E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993`.
The 37 rows below are all regular imports marked missing in the Project 6
Windows census. XCL was inspected in a separate detached checkout at
`d52ff48caade1f5350d513bfffd370396dadfeb6`. Routes are its default HLE
routes. Each named export was checked against its registered implementation.
[Pinned routes](https://github.com/xcl-dev/xcl/blob/d52ff48caade1f5350d513bfffd370396dadfeb6/crates/xcl/src/hle/mod.rs#L104-L192)

## Launch eligibility

XCL expects unpacked files with `MicrosoftGame.config`, x64 Windows,
system Gaming Services/XGameRuntime, DXC and adequate D3D12 support. The
local dump includes the config and Windows has the system XGameRuntime.
XCL's default route still supplies a local offline XUser and refuses the
XStore interface group. Its own `XStoreCreateContext` returns
`E_NOT_SUPPORTED`. The missing prerequisite is a supported XCL launch path
for the pinned image with access to its original title entitlement. The
system DLL's presence alone establishes only that a prerequisite is installed.
The initial provider review stopped here. The user subsequently confirmed
authorization for an offline diagnostic run, which is recorded below.
[Launch requirements](https://github.com/xcl-dev/xcl/blob/d52ff48caade1f5350d513bfffd370396dadfeb6/README.md#building-and-usage) ·
[XStore interface policy](https://github.com/xcl-dev/xcl/blob/d52ff48caade1f5350d513bfffd370396dadfeb6/crates/xcl/src/hle/xgameruntime/api.rs#L91-L103) ·
[Offline XUser](https://github.com/xcl-dev/xcl/blob/d52ff48caade1f5350d513bfffd370396dadfeb6/crates/xcl/src/hle/xgameruntime/mod.rs#L511-L532) ·
[XStore context](https://github.com/xcl-dev/xcl/blob/d52ff48caade1f5350d513bfffd370396dadfeb6/crates/xcl/src/hle/xgameruntime/mod.rs#L1021-L1033)

The observed stock exit remains `0xC0000135` in the Windows loader. The
status gave no module name. The attempt to start the FileIO trace returned
`0x80070005`. These rows contain no startup ordering information.
[Stock launch record](WINDOWS_HOST.md#observed-stock-launch)

## Observed offline XCL launch

Built the unchanged pinned checkout with
`cargo +stable-x86_64-pc-windows-msvc build --locked --release --bin xcl`.
The shared `with-gpu-lock.ps1` lease wrapped a foreground PowerShell helper
which waited for `xcl.exe run <absolute title exe>`. XCL in turn waited for
its host child. The working directory was the title directory. A fresh
`XCL_DATA_ROOT` kept run data outside the dump and Git. Both runs set
`XCL_NETWORK=0` and used the default disabled placeholder-token setting.
The executable matched the pinned hash before and after the runs.

1. Default startup reached XCL's pre-entry shader preparation. After
   13,484 of 26,503 records had been processed, the preparation window was
   closed normally to switch to on-demand translation. XCL logged the
   cancellation and exited with code 2 before entering the game.
2. With the documented `XCL_PREPARE=0` setting and no staged corpus,
   XCL reached the title entry point at 1.071 s, the
   `D3D12XboxCreateDevice` call at 3.830 s, and the first one-plane
   `PresentX` at 6.087 s. The final XCL report counted 1,361 presents.
   Closing the window ended the process at 57.226 s with exit code 0
   and no crash recorded. Both leases released on process exit.

The first named interface gap was the D3D12.X query for
`0742a90b-c387-483f-b946-30a7e4e61458` at 4.210 s. XCL
reported an unknown interface and the title continued to present.
There was no fatal loader module or XStore failure in the observed run.
The run establishes title execution and presentation through XCL's backend.
Entitlement behavior and Project 6's cooperative buffer route still require
separate evidence. The present counter does not measure rendered image quality.
[Pinned preparation behavior](https://github.com/xcl-dev/xcl/blob/d52ff48caade1f5350d513bfffd370396dadfeb6/crates/xcl/src/hle/d3d12x/present/preparation.rs#L35-L65)

The merge scope for PR #7 covers three independently checked paths:

- The stock Windows loader returned `0xC0000135`. The module name remains
  unknown.
- The pinned XCL loader reached its own native D3D12 presentation.
- Project 6's preflight and provider fixtures exercise the import inventory,
  Windows GameInput, app state and standalone DirectStorage factory staging.
  The title's guest DLL binding and a live Project 6 render event remain open.

## Import routes

**Unverified** means implementation present with compatibility unverified.
**Stub** means the relevant operation is acknowledged or answered with a
constant without implementing it. **Contract verified** is scoped to the
exact static title call below. No absent routes were found.

| Import DLL → XCL HLE | Named import | Evidence level | Relevant behavior |
| --- | --- | --- | --- |
| `xmem.dll → kernelx.dll` | `XMemAlloc` | Unverified | Dispatches allocation by attribute class. |
| `xmem.dll → kernelx.dll` | `XMemAllocDefault` | Unverified | Chooses title-visible graphics memory or host allocation using attributes. |
| `xmem.dll → kernelx.dll` | `XMemAllocatePhysicalPages` | Unverified | Allocates synthetic PFNs backed by its title memory window. |
| `xmem.dll → kernelx.dll` | `XMemFree` | Unverified | Dispatches free by attribute class. |
| `xmem.dll → kernelx.dll` | `XMemFreeDefault` | Unverified | Distinguishes graphics allocation from host allocation. |
| `xmem.dll → kernelx.dll` | `XMemFreePhysicalPages` | Unverified | Retires PFNs from the physical-page registry. |
| `xmem.dll → kernelx.dll` | `XMemGetWorkingSetStatistics` | Unverified | Writes the budget and used bytes as two 64-bit fields. |
| `xmem.dll → kernelx.dll` | `XMemIsToolsMemAvailable` | Stub | Returns constant false for its modeled retail state. |
| `xmem.dll → kernelx.dll` | `XMemMapPhysicalPages` | Unverified | Resolves PFNs to contiguous title-visible memory. |
| `xmem.dll → kernelx.dll` | `XMemMapPhysicalPagesScatter` | Unverified | Maps address and PFN arrays rather than a contiguous span. |
| `xmem.dll → kernelx.dll` | `XMemTransferMemory` | Stub | Returns true without transferring memory between budgets. |
| `xmem.dll → kernelx.dll` | `XMemVirtualAlloc` | Unverified | Handles address, size, type, attributes and protection through host memory paths. |
| `d3d12_xs.dll → d3d12_xs.dll` | `D3D12ConfigureVirtualMemoryX` | Stub | Accepts the configuration without configuring equivalent PC state. |
| `d3d12_xs.dll → d3d12_xs.dll` | `D3D12SerializeVersionedRootSignature` | Unverified | Adapts the input and dispatches to the desktop serializer or null backend. |
| `d3d12_xs.dll → d3d12_xs.dll` | `D3D12XboxCreateDevice` | Unverified | Builds an Xbox-facing device around its selected D3D12 backend. |
| `chad.dll → acphal.dll` | `XDspActivate` | Stub | Validates the connection handle and reports success without activating DSP processing. |
| `chad.dll → acphal.dll` | `XDspConnectWithMaximumStreamLimit` | Stub | Allocates a handle with the stream limit, without creating a DSP processor. |
| `chad.dll → acphal.dll` | `XDspDeactivate` | Stub | Validates the handle and reports success without DSP processing state. |
| `chad.dll → acphal.dll` | `XDspDisconnect` | Unverified | Validates and drops the owned connection handle. |
| `chad.dll → acphal.dll` | `XDspSubmitCommand` | Stub | Acknowledges a command without executing it. |
| `xg_xs.dll → xg_xs.dll` | `XGCreateTextureComputer` | Unverified | Consumes a descriptor and builds a texture address computer for supported layouts. |
| `xg_xs.dll → xg_xs.dll` | `XGSuggestSwizzleMode` | Unverified | Computes a swizzle from descriptor fields. |
| `XCRDAPI.dll → xcrdapi.dll` | `DStorageGetFactory` | Contract verified | Recognizes the exact factory IID and puts the HRESULT staging method at slot 8. That XCL setter is a stub that returns success without applying the size. |
| `xapu.dll → acphal.dll` | `XApuConnect` | Unverified | Initializes its decoder connection, data allocation, event and output structures. |
| `xapu.dll → acphal.dll` | `XApuDequeueResult` | Unverified | Copies a packed result from the FIFO or reports no result. |
| `xapu.dll → acphal.dll` | `XApuDisconnect` | Unverified | Drops the decoder connection and frees allocation and event. |
| `xapu.dll → acphal.dll` | `XApuEnqueueCommand` | Unverified | Handles packed commands, decodes supported audio, and enqueues results. |
| `xapu.dll → acphal.dll` | `XApuGetResultCount` | Unverified | Returns the FIFO size and writes it when an output pointer is supplied. |
| `AcpHal.dll → acphal.dll` | `AcpHalAllocateShapeContexts` | Unverified | Allocates context arrays in its APU mapping. It does not execute those contexts. |
| `AcpHal.dll → acphal.dll` | `AcpHalCreate` | Unverified | Creates an owned channel object with a six-slot function table. |
| `AcpHal.dll → acphal.dll` | `AcpHalReleaseShapeContexts` | Unverified | Clears the context arrays and frees their allocations. |
| `AcpHal.dll → acphal.dll` | `ApuAlloc` | Unverified | Allocates aligned host memory and optionally returns a mapped APU address. |
| `AcpHal.dll → acphal.dll` | `ApuCreateHeap` | Stub | Reports success without creating an APU heap. |
| `AcpHal.dll → acphal.dll` | `ApuFree` | Unverified | Removes its address-map entry and frees memory when owned. |
| `AcpHal.dll → acphal.dll` | `ApuIsVirtualAddressValid` | Stub | Returns true without inspecting the address or size. |
| `AcpHal.dll → acphal.dll` | `ApuMapApuAddress` | Unverified | Looks up a synthetic APU address and returns the associated host address. |
| `AcpHal.dll → acphal.dll` | `ApuMapVirtualAddress` | Unverified | Registers host memory and returns its mapped APU address. |

[XMem allocation and free](https://github.com/xcl-dev/xcl/blob/d52ff48caade1f5350d513bfffd370396dadfeb6/crates/xcl/src/hle/kernelx.rs#L1419-L1540) ·
[XMem statistics and budget](https://github.com/xcl-dev/xcl/blob/d52ff48caade1f5350d513bfffd370396dadfeb6/crates/xcl/src/hle/kernelx.rs#L1629-L1650) ·
[XMem tooling and PFN model](https://github.com/xcl-dev/xcl/blob/d52ff48caade1f5350d513bfffd370396dadfeb6/crates/xcl/src/hle/kernelx.rs#L1738-L1765) ·
[XMem PFN exports](https://github.com/xcl-dev/xcl/blob/d52ff48caade1f5350d513bfffd370396dadfeb6/crates/xcl/src/hle/kernelx.rs#L2588-L2645)

[D3D12.X device, serializer and configuration](https://github.com/xcl-dev/xcl/blob/d52ff48caade1f5350d513bfffd370396dadfeb6/crates/xcl/src/hle/d3d12x/mod.rs#L163-L303) ·
[XG entry points](https://github.com/xcl-dev/xcl/blob/d52ff48caade1f5350d513bfffd370396dadfeb6/crates/xcl/src/hle/xg.rs#L514-L568)

[APU heap and address map](https://github.com/xcl-dev/xcl/blob/d52ff48caade1f5350d513bfffd370396dadfeb6/crates/xcl/src/hle/acphal.rs#L293-L374) ·
[SHAPE contexts](https://github.com/xcl-dev/xcl/blob/d52ff48caade1f5350d513bfffd370396dadfeb6/crates/xcl/src/hle/acphal.rs#L391-L474) ·
[HAL channel](https://github.com/xcl-dev/xcl/blob/d52ff48caade1f5350d513bfffd370396dadfeb6/crates/xcl/src/hle/acphal.rs#L616-L634) ·
[XApu commands and results](https://github.com/xcl-dev/xcl/blob/d52ff48caade1f5350d513bfffd370396dadfeb6/crates/xcl/src/hle/acphal.rs#L859-L997) ·
[CHAD connection and DSP](https://github.com/xcl-dev/xcl/blob/d52ff48caade1f5350d513bfffd370396dadfeb6/crates/xcl/src/hle/acphal.rs#L1010-L1089)

## Storage contract

The pinned title caller at VA `0x141d8e4d0` passes the IID at
`0x1462fc7d8` to the factory import and checks for both a non-null output
and `S_OK`. The IID is `62959d11-d45f-4884-a0a3-f7862ea243ae`. It then
calls factory slot 8 at `0x141d8e515` with a single 32-bit size of
`0x02000000` bytes and checks for a failed HRESULT.

XCL recognizes that IID as `IID_FACTORY_X1`. Its slot 8 returns
`S_OK` and ignores the size. VIctory instead applies the requested size
subject to its own worker scheduler floor, which defaults to 256 MiB.
Project 6 translates the verified IID into a separate Windows
`IDStorageFactory` acquisition, forwards the exact 32 MiB request to the
documented Windows HRESULT method, and releases the interface before
unloading the module. Its host-facing diagnostic is distinct from a guest DLL
binding. The provider scope covers acquisition, the staging request, and
cleanup. Queue and file operations need additional title evidence.

XCL and VIctory are GPL-3.0-or-later and were consulted as behavioral
references. The C++ adapter is independently authored and uses Microsoft's
public DirectStorage SDK when supplied at build time.
[XCL factory IID](https://github.com/xcl-dev/xcl/blob/d52ff48caade1f5350d513bfffd370396dadfeb6/crates/xcl/src/hle/dstorage.rs#L76-L84) ·
[XCL factory and staging](https://github.com/xcl-dev/xcl/blob/d52ff48caade1f5350d513bfffd370396dadfeb6/crates/xcl/src/hle/dstorage.rs#L432-L517) ·
[VIctory staging](https://github.com/cyberclanker/victory-rhi/blob/974deee3e5a569c76f03ae9c8bc31e64eae98d9f/crates/victory-hle/src/modules/dstorage.rs#L230-L245) ·
[Xbox staging contract](https://learn.microsoft.com/en-us/gaming/gdk/docs/reference/system/dstorage/interfaces/idstoragefactoryx/methods/idstoragefactoryx_setstagingbuffersize) ·
[Windows staging contract](https://learn.microsoft.com/en-us/windows/win32/dstorage/dstorage/nf-dstorage-idstoragefactory-setstagingbuffersize)

# Project 6

Project 6 is a standalone C++20 graphics compatibility layer. Its first backend
targets Windows and Direct3D 12. Development uses synthetic workloads and keeps
the game executable and assets intact.

The buffer API creates device-local resources. An upload stages only the
requested byte range, while readback is an explicit request. The backend
serializes copy submissions, records the resource transitions, and keeps both
resources alive through the completion fence. This synchronous baseline gives
future queue and allocator changes a byte-for-byte reference. The texture path
accepts tightly packed RGBA8 rows and uses the device's copy footprint to
transfer them between staging memory and a GPU texture.

A same-size texture blit records a full-screen draw on the same queue. It copies
an SRV from a CPU heap into one of two shader-visible slots. A slot and its
command allocator become reusable after their queue fence completes. Each
submission retains its source and target textures until completion.

## Build and test on Windows

Use a 64-bit Windows system with the Visual Studio C++ build tools,
Windows SDK, and CMake 3.20 or newer.

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
.\build\Release\rhi_transfer_test.exe --hardware
```

CTest uses Microsoft's WARP software adapter. The hardware command selects a
D3D12-capable GPU using DXGI's high-performance preference when available. Both
tests verify partial buffer uploads and a 65×7 RGBA8 texture whose rows require
staging padding. Three queued draws use distinct textures and reuse a descriptor
slot before all output pixels are checked. The test also rejects invalid
transfers and blit bindings. GitHub Actions runs these checks on Windows.

## Validate descriptor notifications

The portable descriptor tracker merges overlapping writes into slot ranges.
Its validation mode compares snapshots to find changed slots missing from
those ranges. The synthetic test exercises duplicate writes, word boundaries,
invalid ranges, and several unreported writes. Run it on any host with a
C++20 compiler and CMake.

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build -R descriptor_writes --output-on-failure
```

## Xbox renderer integration

The renderer map and replacement plan at revision `974deee` guide the work.
We build and test host resource operations independently, then verify guest
inputs and compare each adapter operation with its reference behavior.
Addresses and data layouts require verification against the exact executable.
[Renderer map](https://github.com/cyberclanker/victory-rhi/blob/974deee3e5a569c76f03ae9c8bc31e64eae98d9f/docs/rhi-map.md) ·
[Replacement plan](https://github.com/cyberclanker/victory-rhi/blob/974deee3e5a569c76f03ae9c8bc31e64eae98d9f/docs/rhi-replacement-plan.md)

1. **Host buffer and texture transfers.** Verify synthetic round trips first,
   then use the Xbox XG layout evidence to map texture inputs to linear rows.
2. **Descriptor notifications.** The host tracker, reference scan, and
   fence-protected texture SRV slots are in place. Next, connect verified guest
   writers and add the other view types required by the guest adapter.
3. **Transient constants and commands.** Track the lifetimes of constant-ring
   ranges before moving them into host upload memory. Handle command recording
   after the resource and descriptor paths are verified.

[D3D12 heap types](https://learn.microsoft.com/windows/win32/api/d3d12/ne-d3d12-d3d12_heap_type) ·
[Texture staging layouts](https://learn.microsoft.com/windows/win32/direct3d12/upload-and-readback-of-texture-data) ·
[Resource transitions](https://learn.microsoft.com/windows/win32/direct3d12/using-resource-barriers-to-synchronize-resource-states-in-direct3d-12) ·
[Fence completion](https://learn.microsoft.com/windows/win32/api/d3d12/nf-d3d12-id3d12fence-seteventoncompletion)

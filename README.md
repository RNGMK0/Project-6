# Project 6

Project 6 is a standalone C++20 graphics compatibility layer. Its first backend
targets Windows and Direct3D 12. Development uses synthetic workloads and keeps
the game executable and assets intact.

The buffer API creates device-local resources. An upload stages only the
requested byte range, while readback is an explicit request. The backend
serializes copy submissions, records the resource transitions, and keeps both
resources alive through the completion fence. This synchronous baseline gives
future queue and allocator changes a byte-for-byte reference. The texture path
accepts tightly packed RGBA8 rows or a checked linear source with its own byte
offset and row pitch. It copies the pixel rows into the device's staging
footprint and returns tightly packed rows on readback.
Tightly packed transfers also support sRGB RGBA8, R32 float, and RGBA32 float.
The transfer test exercises five copy shapes from a local reference trace with
authored payloads. [DXGI format definitions](https://learn.microsoft.com/en-us/windows/win32/api/dxgiformat/ne-dxgiformat-dxgi_format)
`Device::enqueue_upload` copies the source bytes into a bounded, fence-reclaimed
upload staging ring and submits the transfer on a dedicated D3D12 COPY queue
without waiting for that submission. Graphics and readback operations record a
GPU-side wait on the copy fence only when they touch a resource with
outstanding copy work. Uploads larger than the ring use a transient committed
staging buffer, and the copy allocator waits for its previous submission before
reuse. Device-local resources are suballocated from placed `ID3D12Heap` chunks
with `MakeResident`/`Evict` residency under the DXGI local-memory budget;
`Device::memory_stats`, `trim_vram_to_budget`, and `advance_frame` expose that
state for a 4 GB target.

A same-size texture blit records a full-screen draw on the same queue. Each
draw binds a texture SRV and a CBV for its color multiplier. The backend
copies the views into a shader-visible table and writes the constants into
a persistently mapped upload ring. The submitting fence protects the
descriptor table, constant range, command allocator, and texture references.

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
staging padding. Four queued draws check every output byte after descriptor
and constant reuse, including two draws that sample earlier outputs. The test
also rejects invalid transfers and blit bindings. GitHub Actions runs these
checks on Windows.

With Windows Graphics Tools installed, add `--validate` to the hardware or
WARP test to enable GPU-based validation and check the debug log after the queue
finishes.

To time 120 batches of 16 synthetic 1080p blits on the hardware adapter and
verify the resulting pixels, run the stress executable in Release mode.

```powershell
.\build\Release\rhi_blit_stress.exe --hardware 120 16
```

The output includes CPU enqueue and queue-completion percentiles and two DXGI
local-memory snapshots. It reports synthetic blit throughput.
Append `--gpu-timing` to collect D3D12 timestamps around each draw and its
resource barriers. The WARP stress test also checks that every measured draw
produces a timestamp pair.

`replay_texture_commands` takes an ordered, typed stream of texture creates,
pitched uploads, blits, captures, and releases. The Windows replay test
checks chained blits, the order and bytes of captures, and recovery after
a rejected command. To repeat it on the hardware adapter, run
`rhi_texture_replay_test --hardware --validate` with Graphics Tools installed.

`Device::create_window_surface` attaches a fixed-size two-buffer DXGI swap chain
to a live HWND. `Device::present` draws a matching RGBA8 UNORM texture to the
current back buffer. CTest runs the WARP presentation smoke test with a hidden
window. Run `rhi_presentation_test --hardware --require-visible --validate` to
exercise a visible test window on the hardware adapter with Graphics Tools installed.

The [filtered VIctory reference log](docs/evidence/victory-reference.log) records
the observed copy geometry and streaming events used to guide the tests. See
[PROGRESS.md](PROGRESS.md) for hardware measurements and the remaining backlog.

## Validate descriptor notifications

The portable descriptor tracker merges overlapping writes into slot ranges.
Its validation mode compares snapshots to find changed slots missing from
those ranges. The synthetic test exercises duplicate writes, word boundaries,
invalid ranges, and several unreported writes. Run it on any host with a
C++20 compiler and CMake.

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

## Inventory graphics imports

Run the read-only inventory on a local PE image to list named and ordinal imports,
including delay imports and their lookup and address table RVAs.

```powershell
.\build\Release\p6_pe_import_inventory.exe 'D:\path\to\image.exe' --graphics
```

Omit `--graphics` for the full import list. The output identifies import slots.
Function signatures and call-site behavior require separate evidence.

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
3. **Transient constants and commands.** The host upload ring binds and
   retires per-draw constants with queue fences. Verify guest constant
   layout and timelines before connecting guest writes and command recording.

[D3D12 heap types](https://learn.microsoft.com/windows/win32/api/d3d12/ne-d3d12-d3d12_heap_type) ·
[Texture staging layouts](https://learn.microsoft.com/windows/win32/direct3d12/upload-and-readback-of-texture-data) ·
[Resource transitions](https://learn.microsoft.com/windows/win32/direct3d12/using-resource-barriers-to-synchronize-resource-states-in-direct3d-12) ·
[Fence completion](https://learn.microsoft.com/windows/win32/api/d3d12/nf-d3d12-id3d12fence-seteventoncompletion)

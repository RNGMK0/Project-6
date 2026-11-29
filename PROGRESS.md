# Project 6 progress

The goal is a standalone compatibility layer that runs the target Xbox renderer
on a Windows PC. Completion requires gameplay on the verified title build,
correct rendering, stable sessions, and measured performance on the target
hardware.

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

## Backlog

| Priority | Work | Acceptance evidence |
| --- | --- | --- |
| 3 | Capture the remaining BC1 parameters. | Resolve the observed 66×66 copy’s source mip extent and layout before reproducing it. A 66×66 hit in the available frame logs describes a UAV dispatch. The copy needs its own evidence. |
| 3 | Identify guest shader formats and bindings. | Validate the exact shader container or instruction format and resource bindings using an authorized capture. Compare a host-neutral shader fixture against decoded stage and descriptor metadata. |
| 3 | Decode the verified title's tiled texture and graphics command contracts. | Record the exact resource layout, subresource data and command lifetimes, then compare a decoded texture with a linear reference. |
| 3 | Build the guest-facing graphics adapter and shader translation path. | Run an original fixture through guest input, host command recording, and pixel readback. |
| 4 | Exercise target-title rendering, streaming and presentation. | Compare frame captures, including streets, shadows, and textures under streaming pressure. |
| 4 | Measure stability and performance on the target PC. | Record frame-time percentiles, VRAM budget, CPU and GPU timing, and repeated-run stability. |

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

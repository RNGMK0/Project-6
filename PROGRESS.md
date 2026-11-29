# Project 6 progress

The goal is a standalone compatibility layer that runs the target Xbox renderer
on a Windows PC. Completion requires gameplay on the verified title build,
correct rendering, stable sessions, and measured performance on the target
hardware.

## Verified baseline

- Descriptor write notifications and the reference snapshot scan have portable tests.
- The Windows WARP suite verifies buffer transfers, padded RGBA8 texture transfers,
  and three textured draws with fence-protected descriptor reuse.
- The read-only PE inventory passed synthetic PE32 and PE32+ tests, including
  malformed inputs. It found five named graphics imports in the local x64
  image. `dumpbin` confirmed the names and table locations. A before-and-after
  SHA-256 comparison confirmed identical input bytes.
- MSVC Release and all six CTest cases pass locally. The mapped CBV ring
  preserves distinct constants across four WARP draws that reuse two slots.
  The same pixel checks pass natively on the RTX 3050 Laptop GPU (PCI
  `10DE:25A2`, subsystem `13B61462`, NVIDIA driver `610.78`). The DXGI label
  `NVIDIA GeForce RTX 4090` is a local nickname.
  D3D12 GPU-based validation recorded zero errors for both adapters.
- Host descriptor tables serialize to D3D12 root signatures. The native WARP
  test checks range order, register spaces, offsets, visibility, and all four
  descriptor kinds. The blit binds the translated SRV/CBV table and matches
  all expected pixels on WARP and the hardware adapter.
- WARP compute binds an SRV, a structured-buffer UAV, and a separate sampler
  table from the host-neutral layout. The workload matched all 96 output bytes
  across 15 consecutive integrated runs.

## Backlog

| Priority | Work | Acceptance evidence |
| --- | --- | --- |
| 2 | Add reusable fence-retired UAV and sampler bindings to the host adapter. | Execute overlapping dispatches, retire the bindings safely, and compare readback when the same descriptor slots are reused. |
| 3 | Decode the verified title's texture layout and graphics command contracts. | Compare independent synthetic and authorized local observations against the exact build. |
| 3 | Build the guest-facing graphics adapter and shader translation path. | Run an original fixture through guest input, host command recording, and pixel readback. |
| 4 | Exercise target-title rendering, streaming and presentation. | Compare frame captures, including streets, shadows, and textures under streaming pressure. |
| 4 | Measure stability and performance on the target PC. | Record frame-time percentiles, VRAM budget, CPU and GPU timing, and repeated-run stability. |

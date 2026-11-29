# Project 6 progress

The goal is a standalone compatibility layer that runs the target Xbox renderer
on a Windows PC. Completion requires gameplay on the verified title build,
correct rendering, stable sessions, and measured performance on the target
hardware.

## Verified baseline

- Descriptor write notifications and the reference snapshot scan have portable tests.
- The Windows WARP suite verifies buffer transfers, padded RGBA8 texture transfers,
  and three textured draws with fence-protected descriptor reuse.
- Four named graphics import locations were corroborated in the local executable
  during earlier read-only inspection. They establish discovery evidence only.
- MSVC Release and all three CTest cases pass locally. The mapped CBV ring
  preserves distinct constants across four WARP draws that reuse two slots.
  Hardware pixel checks pass. DXGI's reported name conflicts with the Windows
  and NVIDIA adapter names, so confirm the PCI identity before closing RTX 3050 verification.
- Host descriptor tables serialize to D3D12 root signatures. The native WARP
  test checks range order, register spaces, offsets, visibility, and all four
  descriptor kinds. The blit binds the translated SRV/CBV table and matches
  all expected pixels on WARP and the hardware adapter.

## Backlog

| Priority | Work | Acceptance evidence |
| --- | --- | --- |
| 1 | Add a repeatable read-only graphics import inventory. | Synthetic PE tests cover success and malformed input. Validate the local executable without copying it into Git. |
| 2 | Expand host descriptor support. | Verify view type, format, lifetime and fence retirement with synthetic GPU draws or dispatches. |
| 2 | Verify the existing renderer on the RTX 3050. | Record adapter, driver, test output, and any failures from a native Windows run. |
| 3 | Decode the verified title's texture layout and graphics command contracts. | Compare independent synthetic and authorized local observations against the exact build. |
| 3 | Build the guest-facing graphics adapter and shader translation path. | Run an original fixture through guest input, host command recording, and pixel readback. |
| 4 | Exercise target-title rendering, streaming and presentation. | Compare frame captures, including streets, shadows, and textures under streaming pressure. |
| 4 | Measure stability and performance on the target PC. | Record frame-time percentiles, VRAM budget, CPU and GPU timing, and repeated-run stability. |

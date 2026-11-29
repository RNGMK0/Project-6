# Project 6 handoff

The private GitHub repository is [Project 6](https://github.com/ref434vc-alt/Project-6).
Follow [AGENTS.md](AGENTS.md) for source and evidence rules and use
[PROGRESS.md](PROGRESS.md) to pick the next unfinished task.

## Reproduce the verified baseline

On Windows with MSVC, the Windows SDK, and CMake, build and run the WARP suite.

```powershell
cmake -S . -B build -A x64
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
.\build\Release\rhi_transfer_test.exe --hardware
```

The upstream branch stopped after changing the blit declaration. The backend,
portable CTest target, and four-draw pixel checks now pass on Windows Release.
The mapped constant ring shares the direct-queue fence with each descriptor table
and command allocator. WARP and RTX 3050 Laptop draws match every expected byte.
The hardware run reported PCI `10DE:25A2`, subsystem `13B61462`, and 3962 MiB
of dedicated memory through DXGI. The NVIDIA driver was `610.78`. DXGI displays
the locally configured `NVIDIA GeForce RTX 4090` nickname.
Append `--validate` to the WARP or hardware command to repeat the GPU-based
validation run. Both adapters reported zero D3D12 errors.
The blit now uses the host-neutral descriptor table translator. Its Windows
test deserializes the layout and creates a native root signature on WARP.
A WARP dispatch verifies SRV, UAV and sampler bindings across two reused slots.
The shared descriptor code retires resources for both draws and compute.
Linear texture uploads now accept bounded padded source rows. All ten CTest
cases pass. `rhi_blit_stress --hardware 120 16` verified 1,920 synthetic 1080p
blits per run on the RTX across three runs. See `PROGRESS.md` for timings and
DXGI memory samples.
Use `--gpu-timing` to include queue timestamps around the draws and barriers.
The WARP and RTX runs collected one timestamp pair per measured blit.
The queued upload path retains staging through its fence. The transfer test
overwrites the CPU source after enqueue and checks the subsequent draws on both
adapters. GPU validation and 20 repeated RTX runs passed.
The typed texture replay test passes on WARP and RTX. It checks ordered
captures, resource release before the fence, and recovery after a rejected command.
Five trace-derived linear transfers pass on both adapters, including compact
RGBA32 float readbacks. See `PROGRESS.md` for the fixture scope.
The synthetic BC1 atlas region copy also passes on both adapters with GPU
validation. Reproduce either transfer run with
`rhi_transfer_test.exe --warp --validate` or the `--hardware` equivalent.
This path uses aligned base-level blocks. The observed 66×66 case still needs
its source mip extent and layout before replay.
Typed BC1 atlas replay also passed on WARP and RTX with GPU validation.
The replay fixture checks packed uploads, nonzero region offsets, sentinel
blocks, a full copy into a fresh texture, and capture order after release.
It also samples the BC1 atlas through a native shader view and checks all
240 RGBA8 output pixels.
Repeat with `rhi_texture_replay_test.exe --hardware --validate`.
The transfer suite also verifies explicit mip uploads and readbacks, padded
BC1 edges, tail blocks, and copies between distinct mips of the same resource
on WARP and RTX. Use `rhi_transfer_test.exe --hardware --validate`.
Mip-aware replay also passed strict MSVC CTest and GPU validation on both
adapters. Its captures carry the texture ID and mip index, and the fixture
checks exact bytes across three levels.
The native window smoke test submitted five frames on hidden WARP and five on
the visible RTX window. Repeat with
`rhi_presentation_test --hardware --require-visible --validate`.
The PE import inventory found five graphics imports in the local x64 image.
Names and slot locations agree with `dumpbin`. The input hash was unchanged.
Run `p6_pe_import_inventory <image.exe> --graphics` to repeat the inventory.
Run `p6_shader_inventory <shader.cso|shader.dxil>` on a desktop shader to
report container parts, program kind, and shader model. The inventory passed
authored malformed-input tests and checks against FXC and DXC output.
[Microsoft DXIL format](https://github.com/microsoft/DirectXShaderCompiler/blob/main/docs/DXIL.rst#dxil-container-format)

## Current boundaries

The public renderer research and plan are pinned in the README. The executable
from the local archive has a SHA-256 fingerprint. The reference map gives an
abbreviated hash without specifying its algorithm. Corroborate build-specific
contracts independently. Keep console SDK
material, game files, and extracts outside the repository.

The active local checkout is `D:\Project 6\rhi` on `codex/rhi-continuation`,
based on `rhi-constant-upload` at `7ded38c`. Continue with verified guest
contracts for tiled resources and texture subregions, followed by guest shader
integration and matched gameplay runs. Use the local reference captures for
comparison. A filtered log is in `docs/evidence/victory-reference.log`.

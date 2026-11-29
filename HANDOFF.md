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
and command allocator. WARP and hardware draws match every expected byte. Confirm
the hardware adapter's PCI identity before recording it as an RTX 3050 result.
The blit now uses the host-neutral descriptor table translator. Its Windows
test deserializes the layout and creates a native root signature on WARP.

## Current boundaries

The public renderer research and plan are pinned in the README. The executable
from the local archive has a SHA-256 fingerprint. The reference map gives an
abbreviated hash without specifying its algorithm. Corroborate build-specific
contracts independently. Keep console SDK
material, game files, and extracts outside the repository.

The active local checkout is `D:\Project 6\rhi` on `codex/rhi-continuation`,
based on `rhi-constant-upload` at `7ded38c`. Use the backlog to continue with
the PE import inventory, additional descriptor execution, and target adapter identity.

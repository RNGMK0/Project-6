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

Configure and run CTest on Linux to exercise the portable tests. GitHub Actions
runs the Windows WARP checks on pushes and pull requests. The previous WARP
result covers synthetic graphics operations. Target-title rendering and native
RTX hardware performance remain open. [Previous Windows run](https://github.com/ref434vc-alt/Project-6/actions/runs/46277493211/job/141391931054)

The mapped constant upload ring shares the existing direct-queue fence.
Reservations are tentative while recording, committed before submission, and
reclaimed after completion. Linux tests and the Windows x64 build passed
with strict compiler warnings. The new GPU pixel test still needs WARP execution.

## Current boundaries

The public renderer research and plan are pinned in the README. The executable
from the local archive has a SHA-256 fingerprint. The reference map gives an
abbreviated hash without specifying its algorithm. Corroborate build-specific
contracts independently. Keep console SDK
material, game files, and extracts outside the repository.

The connected VS Code tunnel was visible in an earlier session. A Windows
PowerShell command did not run through it in that session. Use CI for WARP
checks and report RTX results only after a native run.

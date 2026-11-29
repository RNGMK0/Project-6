# Project 6

This repository implements the Project 6 render hardware interface. The first host
backend is Windows Direct3D 12. Keep the RHI independently buildable and runnable
with synthetic workloads. Preserve the game's executable and asset files.

- Put portable host-facing interfaces in `include/project6/` and D3D12 code in
  `src/`. Keep build-specific Xbox ABI adapters separate from the host backend.
- Treat guest CPU addresses, guest GPU addresses, and host resources as distinct.
  Record transfer direction and synchronization explicitly. Keep resources alive
  until the submitting queue completes.
- Validate ABI claims against the exact title build. Record the source revision
  and distinguish reference observations from behavior exercised by a test.
- Follow the renderer research linked in the README. Keep guest adapter paths
  opt-in until their behavior matches the reference workload.
- Keep local title files, graphics dumps, Xbox SDK files, and build outputs out
  of Git. Use small synthetic fixtures in the test suite.
- Run the build and WARP test from the README for graphics changes. Report
  hardware, WARP, and compile-only results accurately.

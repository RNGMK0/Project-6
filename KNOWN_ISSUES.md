# Project 6 — Known Issues Tracker

Authoritative branch: `antigravity/live-native-integration` (worktree `D:\Project 6\rhi-antigravity-adaptive-resume`).

## P0 — Graphics Correctness & World Entry

1. **Deterministic `0x887A0005` (`DXGI_ERROR_DEVICE_REMOVED`) on first 3D world frames**
   - **Status**: Actively isolating via `auto-newgame-debug-2` (`-D3D12Debug`).
   - **Evidence**: Reproduces deterministically on both saved-game and fresh New Game runs (`auto-newgame-1`: `peak L1 = 3,349 / 3,367 MB`, `auto-newgame-ab-1`: `peak L1 = 3,510 / 3,367 MB`) even when `L1` stays below the DXGI budget and `L0` has `>2 GB` free.
   - **Exact failure site**: Immediately follows `split command list (type 2) around mid-list Wait after Write64 (#2)` -> `compute PSO (109,252 B DXIL)` -> `depth UAV twin` stencil & depth plane copies (`#315`), preceded by `slow pre-submit refresh (1,652 ms)`. DRED reports `device state: 0`, `PageFaultVA: 0x0`, `no breadcrumbs`.
   - **Ruled out**: Pure VRAM OOM / budget overflow (proven by `auto-newgame-1` staying at `3,349 / 3,367 MB`).

2. **Blank / black client window during world fade-in and post-menu wait**
   - **Status**: Diagnosed.
   - **Evidence**:
     - Earlier 71,700-present adaptive run (`live-adaptive-detached-menu-20261202-104647`) never entered the 3D world (`3 draws/frame`, `16` PSOs, `0` DirectStorage requests).
     - World-entry runs (`live-save-world-2`, `auto-adaptive-diag-1`, `auto-adaptive-diag-2`, `auto-newgame-1`) show black client frames during shader compilation + initial world frames before hitting `0x887A0005`.

3. **Fixed `SetPipelineState(nullptr)` crash under `-D3D12Debug` (`0xc0000005` in `D3D12Core.dll+0x20a73a`)**
   - **Status**: Fixed in `xcl-antigravity-adaptive-resume` (`real.rs::bind_pipeline_exact` now guards `if raw == 0 { return; }`). Pending live verification in `auto-newgame-debug-2`.

## P1 — Memory Management & Performance

4. **`XCL_TWO_PASS_MB` pressure skips `DispatchMesh` draws**
   - **Status**: Mitigated (`192 -> 256 MiB` in `8a09ba5`), still saw `411` skipped draws at `256 MiB` during world entry. Needs fence-driven reuse or adaptive L0 overflow once `0x887A0005` is resolved.

5. **Per-owner `memory by owner` local vs non-local attribution**
   - **Status**: Open. `memory_report.rs` attributes all `target pages` and `sparse tiles` to `Kind::Video` even when overflow heaps are allocated in `D3D12_MEMORY_POOL_L0`, producing a negative `other` remainder. DXGI segment totals (`local` / `non-local`) remain authoritative.

6. **Internal rendering resolution & GPU frame-time scaling**
   - **Status**: Open (gated on M1 visible 3D world). VIctory reference achieved visible 3D world geometry on this 4 GB RTX 3050 Laptop at `0.5x` internal render scale (`~2 FPS` unoptimized).

## P2 — Compatibility & Tooling

7. **XCL shutdown TLS panic on normal window close (`0xC0000409`)**
   - **Status**: Open (recorded in `HANDOFF_ANTIGRAVITY_INTEGRATION.md`). Does not affect live runtime.

8. **Audible audio output & sustained gameplay input verification**
   - **Status**: `xapu` decodes Opus packets with `0` errors (`97,852+` packets), but audible Windows audio output and 15-minute controllable gameplay remain to be verified after M1 visible 3D world is achieved.

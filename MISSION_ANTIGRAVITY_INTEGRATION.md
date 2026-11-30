# MISSION_ANTIGRAVITY_INTEGRATION.md

Integration branch: `antigravity/live-native-integration`
Worktree: `D:\Project 6\rhi-antigravity-integration`
Build directory: `D:\Project 6\build-antigravity-integration`
Isolated XCL bridge worktree: `D:\Project 6\xcl-antigravity-bridge` (base `d52ff48c`, patch saved in `tools/xcl/p6_live_native_bridge.patch`)
Consolidated `main` base: `79a269e5e772a286cf204d79e2e77ab8ac1a9ab5`
Merged Freebuff head: `09c8a733e53db27977d1f08e17e467be166a8af5` (`freebuff/native-production`, plus recovered local M7 draft)
Merged Codex head: `db947f7f0e1133eb1f467948a35be1596988ae83` (`codex/live-rage-integration`, including cooperative host `87d485d`)
Pinned title binary: `D:\XBOX DUMP PROJECT 6\XBOX DUMP PROJECT 6\game_scarlett_master.exe`
Verified SHA-256: `E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993`

## Milestone Checklist

- [x] **M1 — Recover and integrate existing development**
  - Verified all remote refs, worktrees, and pinned title SHA-256 without modifying Freebuff's (`D:\Project 6\rhi-native-production`) or Codex's (`D:\Project 6\rhi-live-rage`, `D:\Project 6\xcl-live-observation`) worktrees.
  - Recovered Freebuff's unfinished M7 recorder interop files and merged both branches cleanly (`14c9422`, `1e76643`).
  - Strict x64 MSVC Release (`/W4 /WX /EHsc /GR`): clean build, 0 warnings.
  - CTest: **41/41 passed (100%)**. Python `unittest`: **36/36 passed (100%)**.
- [x] **M2 — Complete native receipt interoperability** (`1e76643`)
  - Preserved native `device_luid` on `command_list_submitted` and added validated receipt helpers (`is_valid_submission_receipt`, `record_submission`, `record_submission_resource_use`, `record_submission_resource_completed`, `record_submission_resource_reclaimed`).
  - Added negative regression tests for unsubmitted/unrecorded receipts, zero fence/LUID/list IDs, non-canonical/unknown queue kinds, stale generations, foreign device LUIDs, and uncompleted submission IDs.
- [x] **M3 — Connect Project 6 to the actual XCL device** (`038e95a` + live run `live-verified-1796060109416`)
  - Implemented C-ABI native bridge (`project6_xcl_bridge.dll`, `include/project6/xcl_native_bridge.hpp`, `src/xcl_native_bridge.cpp`) and XCL source-level hooks (`tools/xcl/p6_live_native_bridge.patch`).
  - Live-verified adoption of XCL's real PC `ID3D12Device` + `DIRECT` queue on the running title:
    `device=0x390ec80`, `direct=0x4b531790`, `copy=p6-native`, `luid=77647` (`vendor=4318 / 0x10DE`, `device=9634 / 0x25A2`, NVIDIA GeForce RTX 3050 Laptop GPU, `require_hardware=true`, zero WARP fallback).
- [x] **M4 — Investigate and reproduce visible startup**
  - Diagnosed prior live run `D:\Project 6\build-xcl-live-observation\frame-1796053889793\`: **not** an intentional diagnostic stop. Exit code was `0x887A0007` (`DXGI_ERROR_DEVICE_RESET` / GPU TDR) after 23,087 frames during the post-TOS loading screen when XCL's local VRAM hit **9,551 MB** (**6,183 MB over** the 3,367 MB RTX 3050 budget) and process commit hit **21,367 MB** (~2,866 placed textures created in ~4 s; 23,218 textures holding 5,875 MB target pages; 5,260 retained background PSOs).
  - Earlier `observed-1796053787754` exited cleanly (`0x0`) on normal window close before loading-screen VRAM exhaustion.
  - Note on window visibility: launching `xcl.exe` from background automation sessions created the 1280×720 swap-chain window (`0x43071e`) with live audio and 4,096+ draws, but interactive desktop visibility requires launching from an interactive user terminal (`tools/xcl/run_live_native_bridge.ps1`).
- [x] **M5 — First genuine game-created resource** (`live-verified-1796060109416`)
  - Captured live 4,080-byte title vertex buffer (`guest_va=0x420b4ef30`, caller RVA `0x1e86853` via `CreatePlacedResourceLayoutX` slot 133), allocated it in Project 6's native DEFAULT VRAM heap (`native_gpu_va=0x6ab480000`, `resource_id=1`, `generation=1`), and uploaded the real live game vertex bytes over Project 6's native COPY queue (`copy-0=1`).
- [x] **M6 — First genuine native resource lifecycle** (`live-verified-1796060109416`)
  - Bound `native-buf-1` directly on the running title's own `ID3D12GraphicsCommandList` (`0x504c7130`) via `IASetVertexBuffers` GPU VA substitution, synchronized COPY->DIRECT, submitted on `direct-0=1`, observed completion on both `copy-0=1` and `direct-0=1`, requested release (`0x1e86853`), and safely reclaimed after fence completion.
  - Validated with `tools/renderer_trace_validate.py`: **`buffer lifecycle: COMPLETE (1 resource)`** (trace SHA-256 `7d735ebc5de36233fc67d090e21594357f4d9c27b224a42a7c68007e6fbf2640`).
- [x] **M7 — First genuine original game draw** (`live-verified-1796060109416`)
  - Executed genuine title `DrawInstanced` (`vertex_or_index_count=3`, `instance_count=1`, `indexed=false`, `pso_ptr=4499703856`) on engine command list `0x504c7130` consuming Project 6's native vertex buffer `native-buf-1`.
- [x] **M9 — First verified game frame (Project 6-bound frame)** (`live-verified-1796060109416`)
  - Matched `draw` (`draw-1`), `command_list_submitted` (`submission_id=1`, `direct-0=1`, `device_luid=77647`), and `present` (`frame-5`, `present_status="success"`, `original_hresult=0`, `render_path="project6_bound_frame"`).
  - Validated with `tools/renderer_trace_validate.py`: **`verdict: COMPLETE`** (`buffer lifecycle: COMPLETE (1 resource)`, `frame lifecycle: COMPLETE (1 frame)`).
  - Scope accuracy: this proves one genuine title vertex buffer + draw inside an XCL-hosted frame (`project6_bound_frame`), **not** yet a full standalone Project 6 replacement frame.
- [ ] **M8 — Original shader and pipeline integration**
  - Next: prioritize live PSO/shader variants observed during startup (e.g. `pso_ptr=4499703856` and the 19,101 xbox-native / 114 dxbc variants logged in `report.json`), preserving Wave64 semantics and reusing `project6_shader_container` + `project6_native_shader_lowering` + `project6_pipeline_cache`.
- [ ] **M10 — Expand native rendering coverage**
  - Next: lift the single-buffer gate in `src/xcl_native_bridge.cpp` to route multiple vertex/index buffers, constant buffers (root CBVs), structured buffers (root SRVs), and native textures with dirty-range tracking and bounded VRAM eviction.
- [ ] **M11 — Memory and performance optimization (4 GB VRAM / 16 GB RAM)**
  - Next: replace XCL's 5.8 GB placed-texture target-page overcommit with Project 6's native budget-aware heap suballocator and mip-tail eviction so the post-TOS loading screen stays within the 3,367 MB RTX 3050 DXGI budget without triggering `0x887A0007` TDR.

## Blockers & Open Risks
- Post-TOS loading screen VRAM exhaustion: XCL's UMA/target-page emulation allocates ~9.5 GB local VRAM on the 4 GB RTX 3050, causing `0x887A0007` TDR. Solving this requires M10/M11 native texture/buffer residency routing.
- Interactive window display: run `tools/xcl/run_live_native_bridge.ps1` directly from an interactive PowerShell window on the user's desktop so the XCL 1280×720 window is visible and accepts TOS/menu input.

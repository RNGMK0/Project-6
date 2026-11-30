# MISSION_ANTIGRAVITY_INTEGRATION.md

Integration branch: `antigravity/live-native-integration`
Worktree: `D:\Project 6\rhi-antigravity-integration`
Build directory: `D:\Project 6\build-antigravity-integration`
Consolidated `main` base: `79a269e5e772a286cf204d79e2e77ab8ac1a9ab5`
Merged Freebuff head: `09c8a733e53db27977d1f08e17e467be166a8af5` (`freebuff/native-production`, plus recovered local M7 draft)
Merged Codex head: `db947f7f0e1133eb1f467948a35be1596988ae83` (`codex/live-rage-integration`, including cooperative host `87d485d`)
Pinned title binary: `D:\XBOX DUMP PROJECT 6\XBOX DUMP PROJECT 6\game_scarlett_master.exe`
Verified SHA-256: `E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993`

## Milestone Checklist

- [x] **M1 — Recover and integrate existing development**
  - Verified `origin/main` (`79a269e`), `origin/freebuff/native-production` (`09c8a73`), `origin/codex/live-rage-integration` (`db947f7`), `D:\Project 6\xcl-live-observation` (`d52ff48c` + local patch), and title SHA-256.
  - Recovered Freebuff's uncommitted/untracked M7 recorder interop files from `D:\Project 6\rhi-native-production` without modifying either agent's worktree.
  - Cleanly merged both branches into `antigravity/live-native-integration` with 0 conflicts.
  - Strict x64 MSVC Release (`/W4 /WX /EHsc /GR`): clean build, 0 warnings.
  - CTest: 39/39 passed (100%). Python `unittest`: 36/36 passed (100%).
  - Locked RTX 3050 validation (`tools\with-gpu-lock.ps1`): `rhi_native_device_test --hardware`, `rhi_external_commands_test --hardware` (`copy dependency: inserted=1 copy_submitted=1 copy_completed=0`), and `rhi_memory_manager_test --hardware --validate` all passed.
- [x] **M2 — Complete native receipt interoperability**
  - Fixed root-signature binding and WARP `require_hardware=false` in Freebuff's draft `tests/native_submission_trace.cpp`.
  - Preserved native `device_luid` on `command_list_submitted` in `RendererTraceRecorder`.
  - Added validated receipt helpers in `include/project6/native_submission_trace.hpp` / `src/native_submission_trace.cpp`: `is_valid_submission_receipt`, `record_submission`, `record_submission_resource_use`, `record_submission_resource_completed`, `record_submission_resource_reclaimed`.
  - Added regression coverage for invalid/unsubmitted/unrecorded receipts, zero fence/LUID/list IDs, non-canonical/unknown queue kinds, stale resource generations, foreign device LUIDs, and uncompleted submission IDs.
  - Verified `tools/tests/check_native_submission.py` against `tools/renderer_trace_validate.py`: buffer lifecycle `complete`, frame lifecycle `incomplete` solely at missing `draw`/`present`.
- [x] **M4 (Forensic Diagnosis) — Investigate why the live game closed**
  - Analyzed `D:\Project 6\build-xcl-live-observation\frame-1796053889793\`: NOT an intentional diagnostic timeout.
  - Exit code: `0x887A0007` (`DXGI_ERROR_DEVICE_RESET` — D3D12 device removed / GPU TDR) after 23,087 frames during the post-TOS loading screen.
  - Root cause evidence in `xcl.stderr.log`: local video memory hit **9,551 MB** (**6,183 MB over** the 3,367 MB DXGI budget on the 4 GB RTX 3050 Laptop) and process commit hit **21,367 MB** (system commit 38,535 / 42,757 MB) while creating ~2,866 placed textures (23,218 textures holding 5,875 MB target pages; 5,260 retained background PSOs).
  - By contrast, `observed-1796053787754` exited cleanly (`0x0`) on normal window close prior to loading-screen VRAM exhaustion.
- [ ] **M3 — Connect Project 6 to the actual XCL device**
  - Next active task: inspect XCL's `real.rs` / `device_x.rs` / `list_x.rs` to expose the real `ID3D12Device*` and `ID3D12CommandQueue*` (DIRECT & COPY) to Project 6 via `Device::adopt(Adapter::Hardware, ...)` (require_hardware=true, COM-verified, no silent WARP fallback).
- [ ] **M5 — First genuine game-created resource**
- [ ] **M6 — First genuine native resource lifecycle**
- [ ] **M7 — First genuine original game draw**
- [ ] **M8 — Original shader and pipeline integration**
- [ ] **M9 — First verified game frame**
- [ ] **M10 — Expand native rendering coverage**
- [ ] **M11 — Memory and performance optimization**

## Blockers & Open Risks
- 4 GB VRAM ceiling on RTX 3050 Laptop (`3,367 MB` DXGI budget): XCL's UMA/target-page emulation overcommits to ~9.5 GB during the post-TOS loading screen, causing `0x887A0007` TDR. Native Project 6 memory management (and bounded live capture runs before VRAM exhaustion) are essential.

## Next Steps
1. Inspect XCL `crates/xcl/src/hle/d3d12x/{real.rs,device_x.rs,list_x.rs}` to locate the real PC `ID3D12Device*`, DIRECT/COPY `ID3D12CommandQueue*`, and active `ID3D12GraphicsCommandList*` at `CreatePlacedResourceX` (slot 133, RVA `0x006dd8b`) and command list recording.
2. Bridge XCL source-level integration to Project 6 `Device::adopt` (M3) and capture/allocate one genuine game-created buffer (M5) with real COPY/DIRECT lifecycle + `renderer_trace_validate.py` evidence (M6).

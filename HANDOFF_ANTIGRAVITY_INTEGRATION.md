# HANDOFF_ANTIGRAVITY_INTEGRATION.md

Branch: `antigravity/live-native-integration`
Worktree: `D:\Project 6\rhi-antigravity-integration`
Build directory: `D:\Project 6\build-antigravity-integration`

## Current Verified Checkpoint (M1 + M2 + M4 Diagnosis)

- Integrated consolidated `main` (`79a269e`), Freebuff's `freebuff/native-production` (`09c8a73`) + recovered unfinished local M7 files, and Codex's `codex/live-rage-integration` (`db947f7`, carrying cooperative host `87d485d`).
- Neither `D:\Project 6\rhi-native-production` nor `D:\Project 6\rhi-live-rage` was modified.
- Completed M2 native receipt interoperability (`native_submission_trace.{hpp,cpp}`, `renderer_trace_recorder.{hpp,cpp}`, `tests/native_submission_trace.cpp`, `tools/tests/check_native_submission.py`):
  - `command_list_submitted` preserves `device_luid`, `queue_id`, `queue_kind`, `command_list_id`, `submission_id`, `frame_id`, and actual signalled `fence`.
  - Resource-level helpers (`record_submission_resource_use`, `record_submission_resource_completed`, `record_submission_resource_reclaimed`) enforce receipt validity, lowercase canonical queue kind, matching resource generation, matching device LUID, and actual `device.submission_complete(...)` before emitting completion/reclamation events.
  - Verified against `tools/renderer_trace_validate.py`: buffer lifecycle `complete`; frame lifecycle `incomplete` solely at missing `draw`/`present`.
- Verification run:
  - Strict x64 MSVC Release (`/W4 /WX /EHsc /GR`): clean build, 0 warnings.
  - `ctest --test-dir "D:\Project 6\build-antigravity-integration" -C Release --output-on-failure`: **39/39 passed**.
  - `PYTHONPATH=. python -m unittest discover -s tools/tests`: **36/36 passed**.
  - Locked RTX 3050 (`tools\with-gpu-lock.ps1`): `rhi_native_device_test --hardware`, `rhi_external_commands_test --hardware` (`copy dependency: inserted=1 copy_submitted=1 copy_completed=0`), and `rhi_memory_manager_test --hardware --validate` passed.

## Live Game Exit Root Cause (M4)

Inspected `D:\Project 6\build-xcl-live-observation\frame-1796053889793\`:
- Exit code: `0x887A0007` (`DXGI_ERROR_DEVICE_RESET`, GPU device removed / TDR), **not** an intentional diagnostic stop.
- Occurred after 23,087 frames (Rockstar logo -> TOS accepted -> loading screen) when XCL's local video memory reached **9,551 MB** (**6,183 MB over** the 3,367 MB DXGI budget) and process commit hit **21,367 MB** during heavy placed-texture allocation (~2,866 placed textures in ~4 s).
- Earlier `observed-1796053787754` exited cleanly with `0x0` when closed before loading-screen VRAM exhaustion.

## Next Actionable Work (M3 -> M5 -> M6)

1. Connect XCL's real PC `ID3D12Device*` and DIRECT/COPY `ID3D12CommandQueue*` to Project 6 via `Device::adopt(Adapter::Hardware, ...)` (`require_hardware = true`, verifying NVIDIA RTX 3050 Laptop LUID).
2. Route one genuine game-created buffer from `CreatePlacedResourceX` (slot 133, RVA `0x006dd8b`) into Project 6's native memory manager and validate a complete live JSONL lifecycle with `tools/renderer_trace_validate.py`.

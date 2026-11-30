# HANDOFF_ANTIGRAVITY_INTEGRATION.md

Branch: `antigravity/live-native-integration`
Worktree: `D:\Project 6\rhi-antigravity-integration`
Build directory: `D:\Project 6\build-antigravity-integration`
Isolated XCL bridge worktree: `D:\Project 6\xcl-antigravity-bridge` (built at `D:\Project 6\build-xcl-antigravity-bridge\release\xcl.exe`)

## Verified Live Hardware Checkpoint (M1–M7 + M9)

1. **Integrated foundation (M1 + M2)**:
   - Merged `freebuff/native-production` (`09c8a73`, plus recovered local M7 draft) and `codex/live-rage-integration` (`db947f7`, including cooperative host `87d485d`) onto consolidated `main` (`79a269e`).
   - Completed native submission receipt recorder interoperability (`include/project6/native_submission_trace.hpp`, `src/native_submission_trace.cpp`, `tests/native_submission_trace.cpp`, `tools/tests/check_native_submission.py`) with negative regressions for invalid receipts, wrong queues, stale generations, foreign LUIDs, and uncompleted submissions.
   - Strict x64 MSVC Release (`/W4 /WX /EHsc /GR`): clean build, 0 warnings.
   - Full CTest: **41/41 passed (100%)**. Python suite: **36/36 passed (100%)**.
   - Locked RTX 3050 tests (`tools\with-gpu-lock.ps1`): `rhi_native_device_test --hardware`, `rhi_external_commands_test --hardware`, `rhi_memory_manager_test --hardware --validate`, and `p6_xcl_bridge_test --hardware` (validator `COMPLETE`) all passed.

2. **Live game exit root cause (M4)**:
   - `D:\Project 6\build-xcl-live-observation\frame-1796053889793\` exited with **`0x887A0007` (`DXGI_ERROR_DEVICE_RESET`)** after 23,087 frames during the post-TOS loading screen (not an intentional diagnostic timeout).
   - `xcl.stderr.log` shows local VRAM reached **9,551 MB** (**6,183 MB over** the 3,367 MB RTX 3050 DXGI budget) and process commit hit **21,367 MB** during heavy placed-texture creation (~2,866 placed textures in ~4 s).

3. **First live game-originated native buffer, draw, and validated frame (M3 + M5 + M6 + M7 + M9)**:
   - Local live evidence directory (kept out of Git): `D:\Project 6\build-xcl-antigravity-bridge\live-verified-1796060109416\`.
   - Adopted live XCL RTX 3050 Laptop device (`luid=77647`, `vendor=0x10DE`, `device=0x25A2`, `direct=0x4b531790`, `copy=p6-native`, `require_hardware=true`).
   - Captured live 4,080-byte title vertex buffer (`guest_va=0x420b4ef30`, caller RVA `0x1e86853`), allocated in Project 6 native DEFAULT VRAM (`native_gpu_va=0x6ab480000`), uploaded live vertices via Project 6 COPY queue (`copy-0=1`), bound directly on engine `ID3D12GraphicsCommandList` (`0x504c7130`), executed genuine title `DrawInstanced` (`3` vertices, `1` instance, `pso_ptr=4499703856`), submitted (`direct-0=1`), matched `present` (`frame-5`, `S_OK`, `render_path="project6_bound_frame"`), and safely reclaimed after both fences completed.
   - `tools/renderer_trace_validate.py` verdict on `p6-live-native-trace.jsonl` (SHA-256 `7d735ebc5de36233fc67d090e21594357f4d9c27b224a42a7c68007e6fbf2640`): **`verdict: COMPLETE`** (`buffer lifecycle: COMPLETE (1 resource)`, `frame lifecycle: COMPLETE (1 frame)`).

## Reproduce the Live Native Bridge Run (Interactive Desktop)

Use the permanent interactive launcher (`Launch-Project6-Interactive.ps1`). Even when invoked from a non-interactive or isolated agent desktop (`WinSta0\exebox-*`), it dispatches via an on-demand Interactive Scheduled Task onto `WinSta0\Default`, holds `tools\with-gpu-lock.ps1` for the full lifetime of `xcl.exe`, preserves the warm shader cache and bridge env vars, verifies the child `XCLGameWindow` HWND, and never auto-closes:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File "D:\Project 6\rhi-antigravity-integration\Launch-Project6-Interactive.ps1"
```

- Verified live on `WinSta0\Default` (`SessionId = 1`, `HWND 0x20AB8`, `Class: XCLGameWindow`, `1296×759` outer / `1280×720` client on `\\.\DISPLAY1`, `Visible: true`, `Minimized: false`, `Cloaked: 0`), confirmed visible by user.
- Live trace `xcl-live-interactive-1796060474397.jsonl` (SHA-256 `db29c91b870afb73a87687d7e5e15142c157e8edf2986a931a0fba142ae365d8`) validated `COMPLETE` by `tools/renderer_trace_validate.py`.
- Note: The live session presented 5,416 frames (~29 FPS) before hitting `0x887A0007` (`DXGI_ERROR_DEVICE_RESET`) during `1024×1024` BC1/BC7 placed-texture creation at 32,854 / 36,565 MB system commit (confirming the M11 4 GB VRAM / 16 GB RAM budget bottleneck).

## Next Actionable Steps (M8 -> M10 -> M11)

1. **M10 (Expand native buffer & texture routing)**: Replace the single-buffer proof gate in `src/xcl_native_bridge.cpp` with a bounded pool of routed vertex/index/constant/structured buffers and native textures backed by Project 6's suballocator + dirty-range upload tracking.
2. **M8 (Shader & pipeline integration)**: Capture and lower the live startup shader/PSO variants (starting with the active draws like `pso_ptr=4499703856`) through `project6_shader_container`, `project6_native_shader_lowering`, and `project6_pipeline_cache`, preserving Wave64 semantics.
3. **M11 (4 GB VRAM budget control)**: Route placed textures through Project 6's budget-aware mip-tail eviction so the post-TOS loading screen stays inside the 3,367 MB RTX 3050 budget and avoids the `0x887A0007` TDR.

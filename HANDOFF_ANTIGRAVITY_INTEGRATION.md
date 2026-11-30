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

## M11 Native Texture Memory Management Progress (`40b4d13`)

- Added `LowMemoryProfile::rtx3050_4gb_16gb()` (`2,600 MiB` soft VRAM ceiling, `80%` high-water, `12,288 MiB` commit watermark, `8 MiB` heap chunks, `8 MiB` staging ring, `128×128` streaming mip tail), BC1/BC3/BC5/BC7 typeless+SRGB formats, `Texture2D::active_native_resource()` / `active_mip_offset()` / `active_mip_count()`, and `Device::capture_dred_diagnostics()`.
- Wired live `CreatePlacedResourceX` BC1/BC3/BC5/BC7 sampled 2D textures into Project 6's native `HeapSuballocator` and streaming mip-tail manager (`p6_xcl_try_create_placed_texture`, `p6_xcl_on_texture_srv_create`, `p6_xcl_on_texture_released`) plus `XCL_DRED=1`, `XCL_ACTIVITY=1`, `XCL_TEXTURE_LEVEL_PAGES=1`, `XCL_SMALL_TEXTURES=1`, `XCL_SPARSE_LAZY=1`, and `XCL_PSO_PRESSURE_EVICT=1` in `Launch-Project6-Interactive.ps1`.
- **Live RTX 3050 comparison (`live-interactive-1796063356698` @ `d523c13` vs `live-interactive-1796062194757` @ `40b4d13` vs baseline `live-interactive-1796060474397`):**
  - **Frames survived:** `5,416` (baseline) → `12,528` (`40b4d13`) → **`12,500+` frames (`468 s` / ~7.8 min @ 29.9 FPS, `d523c13`)**.
  - **Crash mode progression:** `0x887A0007` TDR (baseline) → `0x887A0006` DRED page fault (fixed) → `0x887A0001` `DXGI_ERROR_INVALID_CALL` (fixed by consistent original-to-native subresource mapping across barriers, copies, SRVs, uploads, and `title_textures` state tracking) → `0x887A0005` (`DXGI_ERROR_DEVICE_REMOVED` under 7,746 / 3,367 MB local VRAM overcommit at loading→world transition; 0 DRED breadcrumbs, 0 page faults).
  - **Retained background PSOs:** `5,260` (`5,252` unused 600+ frames) → **`22`** (`XCL_PSO_PRELOAD=0`, **99.6% reduction**, warm DXIL cache preserved).
  - **Peak process commit:** `32,854 MB` (baseline) → `17,819 MB` (`40b4d13`) → **`17,595 MB` (`d523c13`, -15.3 GB)**.
  - **Peak local VRAM:** `9,551 MB` (baseline) → `7,785 MB` (`40b4d13`) → **`7,746 MB` (`d523c13`)** (`640` Project 6 native BC textures using only `129 MB` heap, `306` streaming tails with `148 MB` high-mip VRAM reclaimed, `293` SRV adjustments; `15,215` lazy sampled textures at `0 MB`).
  - **Latest verified M11 run (`live-interactive-1796071057778` @ `fd2ee6f` — `XCL_DEVICE_TYPE=lockhart` + large `>=512` BC streaming tails + `XCL_VRAM_POOL_MB=16` + `XCL_PSO_PRELOAD=0`):**
    - **Frames survived:** **`33,600+` frames (~20 minutes @ 29.4–29.9 FPS — 6.2× baseline)**.
    - **GPU errors:** **ZERO** (0 TDR, 0 page fault, 0 `INVALID_CALL`, 0 `DEVICE_REMOVED`, 0 `E_OUTOFMEMORY`).
    - **Peak process commit:** `32,854 MB` (baseline) → **`13,704 MB`** (**-19.1 GB**, cleanly inside 16 GB RAM).
    - **Peak local VRAM:** `9,551 MB` (baseline) → **`5,434 MB`** (**-4.1 GB**; `p6_heap = 13 MB` for `216` live textures with `200` streaming tails, `138 MB` heap reclaimed, `139 MB` mip reclaimed, `target pools free = 7 MB`, `non-local = 1,396 / 7,384 MB`).
    - **Exit cause:** `0xC0000409` in `ucrtbase.dll` (`abort()`/`std::terminate()`), addressed by guarding all `extern "C"` bridge entry points with `try/catch`.

## Next Actionable Steps (M11 Completion -> M10 -> M8)

1. **M11 (Fix `0x887A0001` & reclaim GPU-owned target pages / graphics PSOs)**:
   - Guard per-subresource barriers/transitions in `title_textures.rs` / `list_x.rs` for tail-shifted textures (`rd.MipLevels < console_mips`) to eliminate `0x887A0001`.
   - Extend budget-aware residency/reclamation to GPU-owned `target pages` (`3,751 MB`) and unused background graphics PSOs (`5,252` unused for 600+ frames) so local VRAM stays inside the `3,367 MB` RTX 3050 budget through the loading screen into the offline world.
2. **M10 (Expand native buffer routing)**: Replace the single-buffer proof gate in `src/xcl_native_bridge.cpp` with a bounded pool of routed vertex/index/constant/structured buffers backed by Project 6's suballocator + dirty-range upload tracking.
3. **M8 (Shader & pipeline integration)**: Capture and lower the live startup shader/PSO variants (starting with active draws like `pso_ptr=4499703856`) through `project6_shader_container`, `project6_native_shader_lowering`, and `project6_pipeline_cache`, preserving Wave64 semantics.

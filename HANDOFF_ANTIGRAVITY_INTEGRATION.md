# HANDOFF_ANTIGRAVITY_INTEGRATION.md

## December 1 continuation

- The preserved local Antigravity inputs are in `D:/Project 6/antigravity-300852f-interrupted.patch` and `D:/Project 6/antigravity-xcl-working.patch`. Continue in `D:/Project 6/rhi-antigravity-m11-resume`; the original worktrees retain their edits.
- The older Windows dump from the 33,600-frame run contains exception `0xC0000409` with fast-fail parameter `0x7` (fatal application exit). It does not resolve the call stack that triggered the abort. The later saved session reached about 14,414 frames and exited with `0x887A0001` (`DXGI_ERROR_INVALID_CALL`); DRED provided neither a page fault nor breadcrumbs. That session lacks a bridge hash.
- The exact `300852f` bridge was rebuilt with strict x64 MSVC Release flags and rerun with the GPU lease and the original warm cache. The initial launcher dispatch failed before XCL startup because paths with spaces were passed unquoted. The repaired launcher produced a visible `XCLGameWindow`, and the live trace validator reported `COMPLETE` for one buffer and one correlated frame. Local run: `D:/Project 6/build-antigravity-300852f-check/live-exact-retry-1796074043233`. Trace SHA-256: `fd7d81865c7211466ffc39b2602469e483a791240a7bd19af66beebc08a0bf5d`.
- The exact run stopped during offline loading with `0x887A0001` after 24,000 confirmed presents. The last D3D12 activity included recorded frame 24,206. At removal, the process reported 13,803 MB committed and 5,451 MB local GPU usage against a 3,367 MB DXGI budget. DRED reported neither breadcrumbs nor a page fault. Texture and heap creation returned `DXGI_ERROR_DEVICE_REMOVED` after the device had already faulted. No new WER dump or `0xC0000409` appeared for this run.
- The pinned title SHA-256 is `E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993`. The exact bridge SHA-256 is `902F2E21540E5E66768D8940F4BFF2CECEE4F811F678A3F89B019F3D25A261AC`. The XCL executable SHA-256 is `846B87286F6B658686CA63AD5624C071A3D5F48DF49F9919C6228BD2DF8D8191`.
- `9dffb83` reuses quoted paths for both launch routes, reports early dispatch failures, and records executable hashes. An attempted second launch while the game held the GPU lease returned 75 without starting XCL. Pass `-D3D12Debug` for an instrumented retry.
- `ff9e9a4` preserves the requested D3D12 creation state and allocates only the low mips for tail-first textures. The authored memory fixture uploads into the tail, promotes mip 0 on COPY, and reads both back byte-exactly. The bridge fixture executes a non-COMMON mip transition on DIRECT and waits for the fence.
- `b8fc2d7` retains the texture COM objects with their deferred heap allocations and avoids a destructor abort if device removal made the pending fences unverifiable. The removal test uses an isolated WARP device.
- The strict x64 MSVC Release build passed with `/W4 /WX /EHsc /GR`, all 41 CTests passed, and all 36 Python tests passed. The RTX memory manager (`--validate`), native device adoption, external command recording, and XCL bridge fixtures passed under the lease. The external-command fixture skipped its foreign-command-list case because the runtime reused its WARP device. The generated hardware trace validated `COMPLETE` with origin `authored_fixture`.
- The instrumented retest uses the same XCL binary and the `b8fc2d7` bridge (SHA-256 `890D8B18F16A0D71AF77E945842DAC84A1197C51602C0B01E8C8D9785EA4D606`). Local run: `D:/Project 6/build-antigravity-m11-resume/live-debug-1796108760667`. The launcher verified an interactive window and XCL confirmed the D3D12 debug layer was enabled. The first validation error is `1047`: XCL's sparse queue submitted writes to memory window 0 while a title queue still referenced it. The same error appeared for `UpdateTileMappings` on window 2 and for title submissions while sparse work remained in flight. The instrumented session still presented frames. Correlate these errors with the removal and inspect both directions of the queue dependency in XCL's `sparse.rs`, starting at `before_execute_locked` and the sparse queue's mapping and upload paths. The earlier device removal's causality is still open.


- The debug run exited with `0x887A0001` after 51,600 confirmed presents. Its log records D3D12 message 31 for `CreateShaderResourceView` at line 30043. The 2D array view requested eight mips starting at zero from a six-mip resource. The immediately following line is message 232 for device removal. Earlier errors 1047 (cross-queue sparse access) and 1422 (uninitialized render targets) remain separate findings.


- The XCL adapter previously remapped only `TEXTURE2D` descriptors. `tools/xcl/p6_m11_array_srv.patch` also remaps `TEXTURE2DARRAY` descriptors, preserving slice, plane and LOD clamp. Apply it after `tools/xcl/p6_live_native_bridge.patch` on XCL `d52ff48c`; the base patch is stored as UTF-16 and must be written as UTF-8 before `git apply`. The fence-retirement draft is independent and was excluded from this rebuild.
- Three targeted XCL Rust tests passed. The strict x64 MSVC Release build passed 41/41 CTests and 36/36 Python tests. The leased RTX fixture created a one-slice D3D12 SRV after the remap from eight to six mips. Its authored trace validated `COMPLETE`. Repeat the offline transition in a visible XCL run with `-D3D12Debug` and watch for message 31 and device removal. Gameplay verification is still open.


- The patched XCL Release build succeeded. Its SHA-256 is `C5E2460C300BF49B795368980664DAC7D14C782A3E22C9A1E42D3BEBD45D2FF1`. The visible debug retry is running under the GPU lease in `D:/Project 6/build-antigravity-m11-resume/live-array-srv-1796111258074`. The trace validates one game-created buffer lifecycle and one correlated frame (SHA-256 `eb2eba6dc7af5023ae8f654f1721c50d0c05f52f17584a95794f3de61d50a7e2`). The offline-loading transition that previously failed is still unverified on this build.


- The patched debug run later stalled after its last confirmed milestone of 16,800 presents. The window still responded to Windows and displayed 0 FPS. Draws and submits stopped as the next storage requests drained. No message 31 or device removal appeared before the capture. XCL reported 6,325 MB local GPU use against a 3,367 MB budget at the stall, then a 3,331 MB budget. The overage accompanies the stall and does not establish its cause.
- Local diagnostics in that run directory are `xcl-stall-18524.dmp` (normal thread minidump, SHA-256 `2DEAE0F5A3EED32F0DB973BC120776210E180D4093A23374199A0FA037E64DD3`), `stall-windows-wait-chains.json` and `stall-stack-candidates.txt`. Windows reported no cycle across 148 queried thread chains. The stack scan found candidate XCL frames in resource release and storage write notification, but these are raw stack candidates rather than an unwind. The run remains open for unwinding and a second sample. Compare the same build without the debug layer after the current game closes and releases the GPU lease.


- The Windows debugger unwound the original minidump and a later read-only sample. The same CPU cycle persisted. Texture-creation thread `0x2614` owned the bridge mutex (the MSVC mutex owner field matched in two live samples) while waiting for a D3D12 debug-layer lock in `CreatePlacedResource`. Render-recording thread `0x2e44` was in `OMSetRenderTargets` on the reverse path, holding a D3D12 debug-layer lock while its COM `Release` callback waited for the bridge mutex in `p6_xcl_profile_release`. Upload thread `0x203c` was blocked below `texture_upload::submit`, in the debug layer's command-list `Reset`. XCL host main `0x159c` waited for the title-main thread `0x16e8`, which was sleeping inside title code. The window thread `0x0fa0` was responsive. The late-release worker `0x4288` was sleeping between polls, and the PSO workers were waiting for jobs.
- The last nonzero counter interval had 2 presents and 5 submits. Two zero-submit intervals still processed 111 and 126 DirectStorage requests with zero failures. Later counters stayed at zero and 17 identified storage workers were back in `QueueInner::run` waiting for channel input. The existing telemetry does not count unsent title-side requests. The bridge still recorded and completed its early native COPY and DIRECT fence value 1. Three live samples read the title fence's highest queued signal and completed mirror both at `0x852e`, with no tracked wait on that fence. Four other mirrored fences and XCL's armed GPU-wait count were zero in all three samples. Graphics and copy engines were idle in Windows' per-process counters. GPU ETW required profiling privileges this session lacked, so a complete per-queue kernel fence timeline is unavailable.
- The profile callback already used the same bridge mutex in `300852f`. The eight-to-six SRV fix did not change lock or queue code. Above-budget residency is still a performance problem, but the captured threads show a CPU lock cycle before subsequent queue submissions. They do not show a GPU wait cycle, a mip-promotion wait, or a storage completion blocking those threads.
- Allocation bookkeeping now uses its own mutex with no D3D12 work under it. `tools/xcl/p6_m11_release_lock_order.patch` applies after `p6_m11_array_srv.patch` on the same XCL base. It records native texture ownership when published, claims it once in the resource-release hook without calling back into the rendering lock, and retains the placement until XCL's queue-fence retirement. Do not apply the earlier local retirement draft on top of this patch.
- The raw debugger output and three fence samples are in the stalled run directory (`stall-unwound-threads.txt`, `stall-live-unwound-second.txt`, `stall-live-counters.txt`, `stall-fence-mirror-samples.txt`). Keep these and the dump local. A fresh strict x64 Release build and all 41 CTests passed. The targeted Rust registry test passed. RTX and live comparison are separate validation gates.


- Two additional read-only samples decoded the queue registry and synchronization graph in the stalled binary. It owned one DIRECT, one COPY, and four COMPUTE queues. The only tracked title-fence producer was DIRECT and the sole retained submission had value and sequence `0x852e` (34,094). Its game-visible completion mirror matched in both samples, its wait vector was empty, and the COPY and COMPUTE queues had no entries in that title-fence sequence map. The map does not cover all internal queue submissions. Details are in local `stall-title-queue-graph.json`.
- The stalled process closed normally with exit 0 after collection. Under the shared lease, the RTX memory manager with validation, device adoption, external command recording, native bridge, and XCL fence-retirement regression passed. The external-command fixture again skipped the foreign-WARP corner case because the runtime reused a WARP device. The 36 Python tests passed.
- The fixed XCL and bridge were launched visibly with the same memory profile and D3D12 debug layer. The environment requests sync snapshots at 120, 420, 660, 840, and 1020 seconds. Local run: `D:/Project 6/build-antigravity-stall-fix/live-lock-fix-1796116347780`. XCL SHA-256 `0F0759392E6910D76BD02A2E59CF01E10CE1F51C6DD52DB9F31421EF1DD28ED7`; bridge SHA-256 `64E69DB8BFE771D3E11F1EA58966B8743283925CF122B10F98FA3DF17B9C014D`. The live trace validates one title buffer lifecycle and one correlated frame (SHA-256 `3c863f37578253506785e340262572d45b137d3947b258f2d7d63d031f62b747`). Reaching startup alone does not validate the formerly stalled loading phase.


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

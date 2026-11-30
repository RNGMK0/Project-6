# Native RAGE integration handoff

## Current foundation on main

Code baseline `07247fc` includes the Windows diagnostics from PR #7 and the
authored trace recorder from PR #9, on top of PR #10's deferred mip
retirement. Start here for integration work. The generated trace has an
incomplete buffer at native bind and zero frames. The original title
provider binding and first live Project 6 buffer lifecycle remain open.
[Consolidated verification and isolated host reference](HANDOFF_PR_INTEGRATION.md)

Work in `D:\Project 6\rhi-integration` on `rage-native-integration`.
Freebuff owns `D:\Project 6\rhi`. Integration began at `259699f`, including
XMem G1–G3. PR #4 merged to `main` as `63c3539` with an identical tree. The
integration branch incorporates that commit and PR #5 targets `main`.
Review the latest shared backend branches before each integration round.
[Integration PR #5](https://github.com/RNGMK0/Project-6/pull/5)

## Verified so far

- `7e00600` adds a passive Windows runtime probe. The pinned title matched the
  exact SHA-256, 20 x64 entry ranges, eight writable renderer locations and all
  20 entry prefixes in a non-executing image map. The probe rejects unrelated
  processes. The verified command-list helper publishes through `RenderCtx`.
- Cooperative session registration and both passive draw callbacks pass an
  exact mapped image check with authored contexts. All 20 CTest cases passed.
  A real callback still needs the authorized offline host.
- `5ff50bf` decodes compact `PRIV` direct parameters and serializes desktop
  D3D12 root signatures. All ten original direct signatures round-tripped.
  Desktop DXC rejected their accompanying four-byte LLVM placeholders.
- Use the shared hardware-test wrapper for all RTX activity. It passed
  two-process contention, nonzero exit forwarding and reacquisition tests.
  The Scarlett ABI test passed on RTX 3050 Laptop with GPU validation enabled.
  [Coordination](docs/AGENT_COORDINATION.md)
- The XDAT extractor now reaches bounded native code bytes. One exact
  `32_R` pixel variant lowers through SDK DXC to desktop `ps_6_0`. On WARP,
  its translated original root signature and authored geometry produced
  bit-exact `-2.5`, `0.125`, and `1.75` readbacks. All 19 strict CTests passed.
  [Native shader bring-up](docs/NATIVE_SHADER_BRINGUP.md)

- The trace-linked UInt32 32_R sibling now compiles to desktop DXIL. Its
  original root signature and authored geometry reproduced three bit-exact
  R32_UINT samples on WARP. All 20 strict CTest cases passed.
- Both stages of the recorded UInt32 pipeline now lower to desktop DXIL.
  Using the translated vertex-stage PRIV, WARP matched all pixels of the
  10 by 12 pass for both an authored root buffer and an invalid varying
  header. The raw SRV validator checks the full nonindexed vertex range before
  binding. All 20 strict CTest cases passed again. The RTX 3050 Laptop GPU
  (`10de:25a2`) matched all 120 pixels in each draw under the shared lease.
  D3D12 GPU-based validation reported no errors.
- The bridge preserves stage-specific buffer extent and current address lookup
  across retirement. The paired passive buffer callback classifies success,
  backing-only and failure with the original `AL` and typed metadata. It passed
  with authored objects and the exact title mapped without execution.
- The opt-in buffer route passes the verified create and release callbacks to
  `ScarlettRhiBridge`. The exact image probe now matches 21 entry prefixes and
  four release sites. WARP verified byte-exact buffer upload and readback,
  same-address reuse, and fence-gated retirement with authored callbacks.

- The original A8 shader pair now passes the trace-sized 3840×2160 fixture on
  WARP and the RTX. Each draw preserves the alpha byte for all 8,294,400 pixels.
  Hardware validation reported zero errors. Source vertices are authored.
- Both `DrawInstanced` emission paths inside `0x0bfa70` report a typed vertex
  range from the verified context. The worker exposes one-plane `PresentX`
  arguments and original HRESULT. The lifecycle callback reports the checked
  device result, subsystem completion and shutdown entry. The exact probe
  checks 22 entry prefixes and nine renderer storage locations.
- At the shared graphics SRV step, the first observed root parameter can
  resolve its exact guest GPU address to the paired native buffer. The same
  mapped WARP fixture checks bad slot and bad address cases.
  [Lifecycle notes](docs/RAGE_RENDERER_LIFECYCLE.md)

## Prioritized backlog

1. Capture a typed engine-originated event from a licensing-preserving offline
   host. Use the opt-in buffer route to verify one live creation, byte transfer,
   and release through the native D3D12 resource lifetime.
2. Capture the active PSO, root SRV and draw range together in the running
   title. Use the paired WARP and RTX readbacks as the regression baseline
   for executing the original buffer and shader pair on the native backend.
3. Capture the checked device startup result and join the worker submission
   to a present by frame token, queue identity and observed fence progress.
4. Generalize shader lowering from additional observed PSOs and explicit
   cross-lane semantics. A genuine game-generated frame is the acceptance gate
   before gameplay stability or performance can be measured.

Historical VIctory logs establish reference behavior. Inspected local
launchers register a synthetic active-license provider. A fresh title
session needs an entitlement-preserving offline host. Live resource routing,
general shader lowering and the first genuine title frame remain open.

## Offline host check after PR #5

The pinned title imports `d3d12_xs.dll`, `xg_xs.dll`, `xmem.dll`,
`AcpHal.dll`, `xapu.dll`, `chad.dll` and `XCRDAPI.dll`. None was present
beside the executable or in the two Windows system DLL directories. The
existing VIctory host remains a diagnostic reference. The missing
dependency is an authorized offline host for this exact image that resolves
the Xbox providers while preserving the original entitlement, and exposes
the cooperative create, bind, retirement and fence callbacks.

The strict Windows build's read-only mapping matched 22 function prefixes
and nine renderer storage locations. The authored WARP callback fixture
passed routing, SRV lookup and same-address reuse. The live creation,
upload, bind and fence-gated release remain unverified pending that host.

## One-buffer renderer trace recorder (branch `codex/one-buffer-recorder`)

`RendererTraceRecorder` (`include/project6/renderer_trace_recorder.hpp`,
`src/renderer_trace_recorder.cpp`) writes the `project6.renderer_trace.v1`
JSON Lines the validator consumes. It owns no GPU state and never invents a
fence. The upload fence comes from `Device::copy_fence_observation()` — the
actual COPY queue submission and the observed COPY completion — while
`TransferRecord.fence_value` remains the bridge's transfer-log sequence number
for existing callers and is not treated as a fence. A synchronous CPU wait is
recorded separately as `buffer_wait_observed` (`wait_kind: "cpu"`), which is
completion evidence for that queue. A guest GPU address lookup is
`buffer_resolve` (resolution only); `buffer_bind` is emitted only when a
Project 6 bind is actually observed. A GPU readback is `buffer_readback` (a
read use, not a bind). `buffer_release_requested` is the retirement callback;
`buffer_reclaimed` is a separate call made only after
`ScarlettRhiBridge::retire_completed_fences` observed the fence.

`tests/renderer_trace_recorder.cpp` replays the authored WARP buffer
lifecycle through the same native path `BufferRouting::finish_creation` uses
(`create_observed_buffer`), resolves the binding by guest GPU address, reads
the buffer back as the last GPU use, then releases through
`schedule_retire`/`retire_completed_fences`. It deliberately emits no native
bind, draw or present, and it advances the COPY timeline with an unrelated raw
upload first so the native fence (`copy-q=2`) cannot be confused with the
bridge transfer counter (`1`). Built as `p6_renderer_trace_recorder_test` and
registered in CTest as `rhi.recorder.one_buffer_trace`; it writes
`renderer-trace-warp.jsonl` into the build directory.

Verification on this machine (x64 MSVC 19.44 Release, `/W4 /WX /EHsc /GR`):

```powershell
cmake -S . -B build-recorder -A x64 -DCMAKE_CXX_FLAGS="/W4 /WX /EHsc /GR"
cmake --build build-recorder --config Release --parallel
ctest --test-dir build-recorder -C Release --output-on-failure   # 29/29
python -m unittest discover -s tools/tests                         # 32 tests OK
python tools/renderer_trace_validate.py build-recorder/renderer-trace-warp.jsonl
```

The validator result is `verdict: INCOMPLETE`, `buffer lifecycle: INCOMPLETE
(1 resource)`, `frame lifecycle: INCOMPLETE (0 frames)`, exit `1`, with the
only buffer missing evidence `buffer_bind` and `no frame events`. This is the
honest outcome: the fixture observes upload, CPU wait, address resolution,
readback and fence-gated retirement, but no native bind, draw or present.

### Historical recorder branch verification (2026-11-30)

- Branch `codex/one-buffer-recorder`, PR #9 (draft, base
  `codex/windows-compat-host`).
- Verified code tip: `ae80d700851d95be411b68dc7f94f91c8103502e` (evidence fix
  plus the bytecode-ignore follow-up).
- This handoff edit itself is a documentation-only follow-up on that tip; CI
  also runs on the follow-up branch head.
- Commands actually run:
  `python -m unittest discover -s tools/tests` -> **32 tests OK**;
  `cmake -S . -B build-recorder -A x64 -DCMAKE_CXX_FLAGS="/W4 /WX /EHsc /GR"`,
  `cmake --build build-recorder --config Release --parallel`, then
  `ctest --test-dir build-recorder -C Release --output-on-failure` ->
  **29/29 passed**; validator on the generated WARP trace -> `INCOMPLETE`, with
  buffer missing only `buffer_bind` and frame `INCOMPLETE (0 frames)`.
- CI on the verified tip: [run 46402474949](https://github.com/RNGMK0/Project-6/actions/runs/46402474949)
  and [run 46402464479](https://github.com/RNGMK0/Project-6/actions/runs/46402464479),
  both `warp` completed successfully.
- Live branch tip and its CI: `git rev-parse codex/one-buffer-recorder` and
  https://github.com/RNGMK0/Project-6/actions?query=branch%3Acodex%2Fone-buffer-recorder
  (stable, always resolves to the current head).
- PR #9 is now merged. A complete live buffer lifecycle still needs a
  game-created resource and a native Project 6 bind. Frame proof also
  requires a draw and present.

### Exact connection still needed for a game-created buffer

The recorder is not yet fed by `p6_rage_*` callbacks because `PassiveSession`
can only be opened by `p6_rage_open_passive_session_v1` against the pinned
`game_scarlett_master.exe` image, and that image is not present here (the
missing Xbox providers are recorded above). Once an authorized offline host
maps the image and exposes the cooperative create, bind, retirement and fence
callbacks, feed the recorder at these existing call sites in
`tests/rage_buffer_routing.cpp`:

- `BufferRouting::finish_creation` -> `buffer_created` (resource id) and
  `buffer_upload` (`Device::copy_fence_observation().submitted`); the bridge's
  `transfer_log()` fence stays a sequence number.
- a synchronous upload wait -> `buffer_wait_observed` with the observed COPY
  completion value.
- the verified graphics root-SRV observation -> `buffer_bind` only when the
  bind is actually issued; an address lookup alone is `buffer_resolve`.
- the last draw submitting that buffer -> `buffer_last_use`
  (`Device::current_fence()`).
- `BufferRouting::begin_retirement` -> `buffer_release_requested`;
  `BufferRouting::finish_retirement` plus `retire_completed_fences` ->
  `buffer_fence_completed` and `buffer_reclaimed`.

Keep raw traces under an ignored `local/` path. A real draw and present must
be recorded before the frame lifecycle can pass. The XCL launch remains the
baseline; no new title capture was made on this branch.

## Windows compatibility host

This branch now incorporates `main` at `ea47330` (PR #6 and PR #8) with merge
commit `9779987`. The `CMakeLists.txt` resolution keeps the
`PROJECT6_COPY_FAULT_TESTING` definition together with all host test
registrations. A fresh strict x64 MSVC 19.44 Release build with
`/W4 /WX /EHsc /GR` passed and all 28 CTests passed on the merged tree.

### Historical Windows host branch verification (2026-11-30)

- Branch `codex/windows-compat-host`, PR #7 (draft, base `main`).
- Verified code tip: `421b9c22c43c9325ab933512cffa5389ec3855a0` (merge
  `9779987` plus the merge-verification handoff commit).
- This handoff edit itself is a documentation-only follow-up on that tip; CI
  also runs on the follow-up branch head.
- Commands actually run:
  `cmake -S . -B build-pr7-merged -A x64 -DCMAKE_CXX_FLAGS="/W4 /WX /EHsc /GR"`,
  `cmake --build build-pr7-merged --config Release --parallel`, then
  `ctest --test-dir build-pr7-merged -C Release --output-on-failure` ->
  **28/28 passed**.
- CI on the verified tip: [run 46400764536](https://github.com/RNGMK0/Project-6/actions/runs/46400764536)
  and [run 46400755670](https://github.com/RNGMK0/Project-6/actions/runs/46400755670),
  both `warp` completed successfully.
- Live branch tip and its CI: `git rev-parse codex/windows-compat-host` and
  https://github.com/RNGMK0/Project-6/actions?query=branch%3Acodex%2Fwindows-compat-host
  (stable, always resolves to the current head).
- PR #7 is now merged. Live buffer and frame verification still require an
  authorized cooperative host.

The stock Windows launch under the shared GPU lock created a process and
then exited with `0xC0000135` (`STATUS_DLL_NOT_FOUND`). Preflight found seven
absent regular imports. The status establishes the loader failure without
identifying a first DLL. GameInput acquisition, query and cleanup passed in
the owned Windows fixture. The exact mapped renderer routing fixture passed
on WARP. Live buffer and draw callbacks remain open.

The repeat stock launch with the exact SHA-256 reproduced the same loader
exit. The C++ census found 37 unresolved imports across the seven providers,
548 export matches with compatibility unverified, and two app-state
imports covered by the owned Windows adapter fixture. The full census stays
in the local build directory. An attempted FileIO trace returned access denied.

Next, obtain a loader trace with file-I/O tracing access to identify the
first unresolved module. Connect a provider only after verifying its exact
Xbox interface and loading requirements on a host that preserves entitlement.
The stock launch method, hash, census results, and fixture commands are in
[Windows host notes](docs/WINDOWS_HOST.md).

### XCL and storage provider checkpoint

The local executable at
`D:\XBOX DUMP PROJECT 6\XBOX DUMP PROJECT 6\game_scarlett_master.exe`
matched SHA-256
`E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993`.
The pinned XCL checkout includes a loader route for all 37 unresolved
imports. Several operations are stubs and matching routes alone do not
establish full title compatibility. XCL supplies a local offline XUser and
refuses XStore. The initial review stopped at the unresolved entitlement
path. After the user confirmed authorization, a separate offline XCL
diagnostic entered the title at 1.071 s, reached `PresentX` at 6.087 s,
and exited normally with 1,361 presents after the window was closed.
The first named interface warning was a nonfatal D3D12.X query for
`0742a90b-c387-483f-b946-30a7e4e61458`. The stock loader exit still
supplied no first module name.
[Pinned XCL launch requirements and per-import evidence](docs/XCL_PROVIDER_COMPARISON.md)

The exact image calls `DStorageGetFactory` with IID
`62959d11-d45f-4884-a0a3-f7862ea243ae`, then requests 32 MiB at factory
slot 8. The host-side adapter passed the owned fixture and the standalone
Microsoft DirectStorage 1.2.3 check. Two runs under the shared lease
accepted 32 MiB once both Microsoft DLLs were staged beside the host.
Fresh x64 MSVC 19.44 Release builds with `/W4 /WX /EHsc /GR` passed
25/25 CTests with and without the optional DirectStorage headers.
The title's guest import still requires a verified loader binding.
[Storage check and deployment evidence](docs/WINDOWS_HOST.md#directstorage-factory-check)

Next, connect the existing passive session and buffer route to an authorized
cooperative host for the pinned image. The host must register the loaded
title base and supply the verified call-site observations and backing span
for one `grcBuffer`, then supply its root SRV bind and retirement fence.
Capture create, upload, bind and fence-gated release with one resource
identity. XCL used its own renderer and supplied none of those Project 6
callbacks. The separate stock Windows loader trace still needs file-I/O
tracing access. The last attempt returned `0x80070005`.

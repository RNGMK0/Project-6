# Cooperative Windows host handoff

## Consolidated foundation

PRs #10, #7 and #9 are now on `main` at code baseline `07247fc`. Use
that foundation for independent development. The cooperative host code at
`87d485d` remains isolated and experimental. Its live trace contains only
the header, and the first genuine routed buffer remains open.
[Consolidation handoff](https://github.com/RNGMK0/Project-6/blob/main/HANDOFF_PR_INTEGRATION.md)

## Isolated repair and live verification

Branch `repair/cooperative-native-lifetime` preserves `cd72052` and stays
experimental. Native bind validates device ownership, ensures residency,
uses the tracked buffer state and pending COPY dependency, and retains
the native resource through DIRECT submission. The recorder uses the
exact COPY upload fence and reports the observed CPU wait. Its DIRECT
receipt identifies the standalone Project 6 list. Release unregisters
unselected candidates as well, checks the original retirement identity,
and reports reclamation only after the matching retirement is dequeued
with observed fence completion. Flush no longer invents a title release.

The first live retry returned attach code 3 because the DLL was outside
the jump's signed 32-bit range. The repaired installer checked the
original call bytes and placed an executable relay within reach.
The second offline run, using create-only mode, verified the same title
hash, installed the relay and returned attach code 0 at 3.369 s. The
title entered at 3.371 s and XCL reached `PresentX` at 12.469 s.
Normal window close returned code 0. XCL reported 611 presents.
The Project 6 trace contained only `trace_header`. Its validator
returned INCOMPLETE, zero resources, zero frames. The verified
`0x4ec5491` create call emitted no callbacks in this run.

Next, identify an exercised buffer create and matching teardown on the
authorized host. Start with the pinned `0x4ec54f0` and `0x006dc20`
paths and correlate them with XCL's placed-resource translation.
Verify the original arguments and backing lifetime before adding a route.
The next accepted trace must contain a real `buffer_created` and the
same resource through upload, bind, and fence-gated release.
The existing stubs remain experimental pending unwind and active-site
coverage. Raw launch and trace files are kept under the local build
directory.

Re-run the create-only check from the branch:

```powershell
$env:P6_COOPERATIVE_HOOKS = 'create'
pwsh -NoProfile -File tools\with-gpu-lock.ps1 (Get-Command pwsh).Source -NoProfile -File tools\run_live_capture.ps1 -EvidenceDir $evidence -Xcl $localPatchedXcl -HostDll $hostDll
```

Use a fresh local evidence directory and stage the branch's
`project6_rage_runtime.dll` beside the local patched XCL executable.
Use the normal XCL window close to end this diagnostic.

The combined code at `fa3b549` passed a fresh strict x64 MSVC Release build,
35/35 CTests, and 33/33 Python validator tests. The RTX 3050 Laptop lease
covered the full foundation hardware suite plus the cooperative bind,
foreign-device rejection, early release and address reuse, and async COPY
before bind. The generated RTX trace proved one authored buffer lifecycle
with zero frames. The memory soak completed 1,460 cycles. The 12-round
eviction benchmark had zero full drains and reclaimed 4,718,592 bytes.

## Original cooperative host checkpoint

Branch `codex/cooperative-renderer-host`, based on recorder tip
`9086a590d85ac6c9286f92966dca00220cf84e65`. No merge, no change to PR #7,
PR #9, `main` or the eviction branch.

## What is implemented

- `project6_cooperative_host.dll` loads inside the authorized XCL host after
  the pinned title is mapped and before its entry point. It opens the real
  passive session with `p6_rage_open_passive_session_v1`, which verifies the
  pinned SHA-256 `E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993`
  and the mapped image.
- Verified detours in `cooperative_hooks.asm`:
  - `0x4ec5491` grcBuffer paired creation (5-byte call),
  - `0x032321` graphics root-SRV binder call (6-byte call; the observer keeps
    using the verified `0x03230e` instruction address),
  - release sites `0x4fafd7f`, `0x24736e8`, `0x2496d42`.
  Site `0x1b4da37` is excluded: it does not carry a grcBuffer object in RCX
  and stalls the title (observed live).
- `ScarlettRhiBridge::bind_observed_buffer_srv` and
  `Device::bind_buffer_srv` issue a real D3D12 root-SRV bind on a DIRECT
  command list and submit it. `buffer_bind` is recorded only after that
  submission exists; there is no bookkeeping-only bind.
- `CooperativeHost` records the first routed game buffer's creation, COPY
  upload, observed COPY completion, COPY→DIRECT synchronization, native bind,
  last use, per-queue completion, release request and fence-gated reclamation.

## Build

```powershell
cmake -S . -B build-cooperative -A x64 '-DCMAKE_CXX_FLAGS=/W4 /WX /EHsc /GR'
cmake --build build-cooperative --config Release --parallel
ctest --test-dir build-cooperative -C Release --output-on-failure   # 30/30
python -m unittest discover -s tools/tests                           # 32 tests OK
```

Authored WARP regression:

```powershell
.\build-cooperative\Release\p6_cooperative_host_test.exe .\build-cooperative\renderer-trace-cooperative.jsonl
python tools\renderer_trace_validate.py .\build-cooperative\renderer-trace-cooperative.jsonl
```

Result: `origin_kind: authored_fixture`, **buffer lifecycle COMPLETE** (one
resource: created, uploaded, synchronized, natively bound, last use,
completion, release, reclamation), **frame lifecycle INCOMPLETE (0 frames)**.
The frame path deliberately has no draw or present. The pre-existing
`rhi.recorder.one_buffer_trace` fixture still reports `INCOMPLETE` at
`buffer_bind`, and all 30 CTests pass.

## Live capture command

The runtime integration is a small XCL source patch, kept here as
`tools/xcl/p6_cooperative_attach.patch` (it adds the opt-in
`XCL_P6_COOPERATIVE_HOST` load/attach and shutdown call in
`crates/xcl/src/host.rs`). Apply it to the pinned XCL checkout, rebuild:

```powershell
git -C D:\Project 6\xcl-upstream-d52ff48 apply D:\Project 6\rhi-cooperative-host\tools\xcl\p6_cooperative_attach.patch
cargo +stable-x86_64-pc-windows-msvc build --locked --release --bin xcl
```

The host DLL depends on `project6_rage_runtime.dll`; stage it beside
`xcl.exe` (the application directory is searched for dependencies) or add the
host Release directory to `PATH`.

One repeatable capture:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\with-gpu-lock.ps1 `
  powershell -NoProfile -ExecutionPolicy Bypass -File tools\run_live_capture.ps1 `
  -EvidenceDir "D:\Project 6\rhi-cooperative-host\local\live-final" -Seconds 30
```

The script verifies the pinned title hash before launch, sets
`XCL_NETWORK=0`, `XCL_PREPARE=0`, `XCL_RUN_SECONDS`, the absolute host DLL and
trace/log paths, and runs `xcl run <title>` under the shared GPU lease.
Raw traces stay under the ignored `local/` path.

## Live result (2026-11-30)

- Host attach: `rc=0`; the session verified the pinned image at base
  `0x5368709120` (XCL's preferred mapping).
- Title execution: **196 PresentX calls / 196 frames in 15 s** with the host
  loaded and the create hook installed (all hooks without hooks: 160 frames in
  12 s; create-only was stable).
- The create hook at `game_scarlett_master.exe+0x4ec5491` was **never
  executed** in that session: zero `create begin` diagnostics, so no game
  buffer was routed, uploaded, bound or reclaimed.
- The root-SRV hook alone completes a frame but is expensive; with on-demand
  XCL shader compilation it did not reach a routed bind before the run ended.
- Last live event actually observed: the `trace_header` (no buffer event).
- First missing event: **`buffer_created`**, then `buffer_bind`.
- Runtime location where work must continue: the `grcBuffer` vtable/ctor path
  `game_scarlett_master.exe+0x4ec5430` → `0x4ec54f0` → `0x006dc20`, or the
  XCL `CreatePlacedResourceX1` translation under
  `crates/xcl/src/hle/d3d12x/`. The paired observer at `0x4ec5491` is not on
  this title build's startup path.

## Next action

Hook the actual buffer creation path above (or XCL's placement translation),
feed the same `BufferRouting`/`ScarlettRhiBridge` identities, and rerun the
command. The native bind, fence evidence and fixture are already in place; the
missing piece is the live `buffer_created` event. Keep the XCL patch local
unless the XCL maintainers accept it, and do not merge this branch.

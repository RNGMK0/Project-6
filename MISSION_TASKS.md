# MISSION_TASKS.md — native production renderer

Branch `freebuff/native-production`, worktree `D:\Project 6\rhi-native-production`, based on
consolidated `main` `79a269e`. This file is the source of truth for this mission. Status is only
`done` when code, tests and the recorded command back it up. The previous file in this path was the
native-memory workstream roadmap; its history remains in Git.

Scope: native resource interoperability, command recording/submission, ownership, synchronization,
lifetime, backend correctness and hardware efficiency. Codex owns XCL integration, live RAGE
discovery, engine ABI, the cooperative host and the first live game buffer/frame. Nothing here
duplicates that or claims live game evidence.

## Roadmap and status

- [x] **M1 — Consolidated backend audit** (audit complete for M2–M6 scope; see checklist below)
- [x] **M2 — Native D3D12 device interoperability** — `Device::adopt`, `tests/native_device.cpp`
- [ ] **M3 — External command-list integration**
- [ ] **M4 — Submission receipts and execution evidence**
- [ ] **M5 — Production resource lifetime tracking**
- [ ] **M6 — COPY, DIRECT and COMPUTE synchronization**
- [ ] **M7 — Native game buffer management**
- [ ] **M8 — Dynamic upload and streaming efficiency**
- [ ] **M9 — Descriptor interoperability and scalability**
- [ ] **M10 — Resource state correctness**
- [ ] **M11 — Native graphics pipeline readiness**
- [ ] **M12 — Production draw submission contract**
- [ ] **M13 — Memory pressure and 4 GB VRAM optimization**
- [ ] **M14 — Hot-path CPU overhead reduction**
- [ ] **M15 — Multithreaded stress and negative testing**
- [ ] **M16 — Trace and diagnostics interoperability**
- [ ] **M17 — Integration readiness and handoff**
- [ ] **M18 — Final combined verification**

## M1 — Consolidated backend audit — findings

Suitable for real runtime integration as-is:

- `Device` owns a D3D12 device, a DIRECT queue, four COPY slots and a bounded 16 MiB staging ring,
  with real fences (`current_fence`, `completed_fence`, `copy_fence_observation`).
- `Buffer`/`Texture2D` resources are placed through the heap suballocator and retired behind direct
  and copy fences; the deferred block list is bounded.
- `upload`/`enqueue_upload`/`readback` already distinguish COPY completion from DIRECT completion.
- `RendererTraceRecorder` has separate created/upload/synchronize/bind/last-use/release/reclaimed
  events with per-queue fence identities.

Fixture-oriented or still missing:

- The only `Device` constructor creates its own adapter, device and queues. There was no way to
  target a runtime-owned device, so resources could not be shared with a cooperating host.
- Command recording is internal only: `blit`, `upload`, `transition_barriers` and `bind_buffer_srv`
  (experimental branch only) record onto Project 6-owned lists. There is no checked interface for a
  runtime-supplied `ID3D12GraphicsCommandList`, and no explicit foreign-device error.
- The recorder emits buffer events but there is no submission receipt object tying a recorded
  operation to an actual `ExecuteCommandLists` call, queue, fence and resource generations.
- Draw, render-target and pipeline binding contracts are fixture/production-missing (M12), and the
  descriptor pool is internal (M9).

## M2 — Native D3D12 device interoperability — DONE

Implementation:

- `include/project6/rhi.hpp`: `ExternalDeviceContract`, `Device::adopt`, `Device::is_external_device`.
- `src/d3d12_device.cpp`: adopted-device `State` constructor; DXGI adapter lookup from the device's
  own LUID; hardware/WARP kind validation; queue type + `ID3D12DeviceChild::GetDevice` identity
  checks; a real empty-list submission probe with a 5 second bound on both borrowed queues; shared
  capability/fence/allocator/staging initialization.
- `tests/native_device.cpp`: positive WARP adoption with buffer upload/readback through the borrowed
  DIRECT and COPY queues; COM reference-count stability across the adopted device's lifetime; the
  runtime device and queues remain usable after cleanup; adoption with an internally created COPY
  queue; wrong-queue-type rejection; null device/queue rejection; explicit WARP refusal for a
  hardware request; explicit software opt-in; hardware adoption (`--hardware`).

Verification actually run:

```text
cmake -S . -B build-native -A x64 -DCMAKE_CXX_FLAGS="/W4 /WX /EHsc /GR"   clean
cmake --build build-native --config Release --parallel                    clean
rhi_native_device_test.exe                                                passed (WARP)
ctest --test-dir build-native -C Release --output-on-failure              31/31 passed
python -m unittest discover -s tools/tests                                32 tests OK
```

Commit: recorded in the branch history for this milestone.

Remaining limitations: the WARP runtime reuses one device object, so the foreign-device queue
negative check runs only when the runtime produces a genuinely distinct device (hardware
configuration); it is skipped on a WARP-only machine rather than faked. Borrowed queues must outlive
the adopted `Device`; a runtime that destroys them first violates the contract (Project 6 holds one
COM reference but cannot make a destroyed queue executable).

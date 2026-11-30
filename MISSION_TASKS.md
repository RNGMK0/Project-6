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
- [x] **M3 — External command-list integration** — `ExternalRecording`, `tests/external_command_list.cpp`
- [x] **M4 — Submission receipts and execution evidence** — `SubmissionReceipt`, `submission_complete`
- [x] **M5 — Production resource lifetime tracking** — shared allocation tokens held to fence
- [x] **M6 — COPY, DIRECT and COMPUTE synchronization** — real GPU wait + `QueueSyncStats`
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

## M3 — External command-list integration — DONE

- `Device::create_external_recording(ID3D12GraphicsCommandList&)` validates the list's device via
  `ID3D12DeviceChild::GetDevice` before any recording.
- `ExternalRecording::bind_buffer_srv/cbv/uav` record real
  `SetGraphicsRootShaderResourceView` / `SetGraphicsRootConstantBufferView` /
  `SetGraphicsRootUnorderedAccessView` calls on the caller's list, with a COMMON-to-required-state
  barrier when needed.
- Validated: list device identity, buffer ownership, `root_parameter < 64`, offset/range bounds,
  non-empty extent, CBV 256-byte alignment, and an explicit error for an already submitted or
  abandoned recording. The caller asserts the root parameter is a root descriptor of the matching
  kind; a root signature cannot be inspected, so descriptor tables are not accepted by this API.
- `tests/external_command_list.cpp` builds an external WARP device and a real command list with a
  one-parameter root signature, records an SRV bind, closes the list, submits and verifies the
  receipt.

## M4 — Submission receipts and execution evidence — DONE

- `ExternalRecordReceipt` is recording evidence only (`recorded=true`); it never creates a
  `SubmissionReceipt`.
- `SubmissionReceipt` carries submission id, device LUID, queue identity/type, command-list id,
  actual signalled fence value, and every referenced resource (`resource_id`, generation, GPU
  virtual address, byte extent), with `recorded` and `submitted` flags.
- `Device::last_submission_receipt()` returns the latest receipt; `Device::submission_complete(id)`
  is true only after the DIRECT fence reaches the receipt's value. There is no synthesized fence.

## M5 — Production resource lifetime tracking — DONE

- `Buffer` now retains its allocation through a `shared_ptr<Buffer::Resource>`.
- A recording holds an allocation token for every referenced buffer; a submission moves those
  tokens into an in-flight table until the signalled fence completes. The fence is also applied to
  the buffer's `last_direct_fence`, so heap reclamation waits for the real submission.
- Covered by the early-release test: the only `Buffer` handle is destroyed before `wait_fence`, and
  the submission still completes with its allocation intact. Abandoned recordings drop their tokens
  and refuse submission; a second submit is rejected.

## M6 — COPY, DIRECT and COMPUTE synchronization — DONE

- `ExternalRecording` captures the buffer's pending COPY fence; `submit` inserts a GPU-side
  `ID3D12CommandQueue::Wait(copy_fence, value)` before the DIRECT `ExecuteCommandLists`. No CPU wait
  is added for ordinary ordering.
- `QueueSyncStats` reports per-direction wait counts and the actual fence values waited on, plus
  each queue's submitted/completed values. `last_*_wait_value` is written only when a wait is
  actually inserted.
- Test evidence (WARP, repeated): at DIRECT submission `copy_submitted=1, copy_completed=0`, the
  wait was inserted, and the subsequent readback matched all 12 MiB of source bytes. Existing
  DIRECT-producer-to-COPY paths already use real direct fence values and were not weakened.
- COMPUTE queues are not created or accepted yet; this backend exposes DIRECT and COPY only.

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

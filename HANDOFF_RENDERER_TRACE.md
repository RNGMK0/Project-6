# Renderer trace validation handoff

## Current foundation on main

PR #9 landed as `07247fc` after retargeting to `main`. Its generated-trace
gate checks the COPY upload and wait, DIRECT readback, and one resource
generation through retirement. The authored fixture expects an incomplete
buffer at native bind and zero frames. The first live Project 6 lifecycle
remains open.
[Consolidated verification](HANDOFF_PR_INTEGRATION.md)

Status: offline validator ready for the first renderer capture.

- Branch: `opencode/renderer-trace-validation`
- Implementation commit: `c25d99abeb2b013d43448f5d6ce109968ae4d979`
- Base: `88fc112` (`main`, last verified)
- Changed: `tools/renderer_trace_validate.py`, `tools/tests/`, this handoff.
- Not changed: live runtime, compatibility host, memory backend, XCL launch, existing PR branches.

## Run it

```powershell
python tools/renderer_trace_validate.py tools/tests/fixtures/complete_authored_trace.jsonl
```

The default output is a short human verdict. For the machine result:

```powershell
python tools/renderer_trace_validate.py <trace.jsonl> --format json
python tools/renderer_trace_validate.py <trace.jsonl> --json-out result.json
```

Exit codes: `0` complete, `1` incomplete, `2` invalid. The tool uses only the
Python standard library and never opens the title image, a GPU, or a runtime
session.

## What is checked

**Buffer lifecycle** joins `buffer_created`, `buffer_upload`, `buffer_bind`,
`buffer_last_use`, `buffer_fence_completed`, `buffer_release_requested`, and
`buffer_reclaimed` by `(session_id, buffer_id, generation)`. Generation reuse is
a separate chain. A release request is not reclamation. If upload happens on a
different queue from the binding, or on the COPY queue before a DIRECT binding,
an explicit `buffer_synchronize` is required between the two events. Fence
values are compared only when the fence queues match; values on different
queues are separate timelines.

Completion evidence is required for **every** fence timeline that touched the
buffer, not only the queue that happens to reclaim it. Each upload and each
`buffer_last_use` creates a requirement for a later `buffer_fence_completed`
on that same queue whose value covers the requirement. A later DIRECT use and
completion cannot stand in for an outstanding COMPUTE use: the COMPUTE
completion is still missing and the resource stays `incomplete`.

A `buffer_synchronize` must signal at or above the highest producer fence
observed on `from_queue_id` before the sync. If the producer's last use needs
`compute-q=50`, a signal of `compute-q=1` is a `sync_fence_regression`. The
consumer must then record `buffer_fence_completed` on `to_queue_id` at or
above the `wait_fence` value, after the sync; otherwise the result is
`cross_queue_wait_regression` plus missing evidence. Reclamation that precedes
the covering completion is `reclamation_before_fence_completion`.

**Frame lifecycle** joins `draw`, `command_list_submitted`, and `present` by
`(session_id, submission_id)` and checks that `frame_id`, `queue_id`, and
`command_list_id` agree. A successful present requires
`present_status == "success"` and a non-negative `original_hresult`.
A failed or occluded present is reported as such and leaves the path
incomplete. Events that merely occur next to each other in the log never
substitute for a missing identity or stage.

The result distinguishes `complete`, `incomplete`, and `invalid`. Missing
fields and missing stages are `incomplete` with the exact evidence path.
Malformed JSON, unsupported schema, unknown event types, and duplicate `seq`
are `invalid`.

## Trace format

The first non-blank line is a `trace_header`:

```json
{"type":"trace_header","schema":"project6.renderer_trace.v1","origin_kind":"live_session","origin_id":"run-0001","producer":"host-recorder","created_utc":"2026-11-30T00:00:00Z","capture_run_id":"capture-run-0001","build_id":"sha256:...","source":"offline-host"}
```

`origin_kind` is `authored_fixture`, `reference_capture`, or `live_session`.
A live trace must include `capture_run_id`, `build_id`, and `source`; otherwise
the result is incomplete and the origin is preserved but flagged. Reference
captures must include `source`. Authored fixtures use `origin_id` as their
fixture identity.

Every following line is one event object with `type`, `seq`, `session_id`, and
the event fields. `seq` is the explicit order. Identities may be strings or
non-negative JSON integers, so the existing `uint64` callback values can be
recorded directly. `frame_token` is accepted as an alias for `frame_id` on
frame events. The full event list and field requirements are in the tool
docstring and `_validate_buffers` / `_validate_frames`; the owned fixture is
the shortest working example.

## What the current observer already provides

| Observation | Available fields |
| --- | --- |
| `BufferObservation` | `call_rva`, `target_rva`, `element_count`, `backing_bytes`, `resource_width`, `element_stride`, `usage_flags`, `present_fields`, pool flags, `result`, `requests_cbv`, `owns_backing` |
| `BufferBinding` | `backing`, `resource`, `gpu_address` |
| `BufferRetirement` | `backing`, `resource`, `call_rva`, `target_rva`, `usage_flags`, `pool_flags`, `requests_cbv`, `owns_backing` |
| `NonIndexedDrawObservation` | `call_rva`, `target_rva`, `dirty_mask`, topology/shading fields, `vertex_count`, `instance_count`, `first_vertex`, `first_instance` |
| `GraphicsRootSrvObservation` | `guest_gpu_address`, `root_parameter` |
| `PresentObservation` | `frame_token`, `call_rva`, `plane_count`, `resource_count`, `color_space`, `present_flags`, `original_hresult` |
| `RendererLifecycleObservation` | `instruction_rva`, `present_slots`, `phase`, `device_result` |

## What the recorder must supply

These fields are not available in the current observation structs:

- `session_id`; capture-local `buffer_id` and `generation`; `seq`.
- Upload queue, queue kind, upload submission, and the **actual queue
  fence** (`Device::copy_fence_observation().submitted`). The bridge's
  `TransferRecord.fence_value` is a transfer-log sequence number, not a fence,
  and must not be recorded in `fence`.
- The binding event itself, plus its queue and command list.
- Last-use queue and fence; release must be separated from actual reclamation,
  and reclamation must be recorded after the fence is observed.
- `buffer_wait_observed` (`wait_kind`, `queue_id`, `fence`) when the host
  performs a CPU wait. A CPU wait that observed the queue fence complete is
  completion evidence for that queue; it is kept separate from the upload
  submission. Use it instead of an additional `buffer_fence_completed` only
  for the wait that actually happened.
- `buffer_resolve` (`gpu_address`) for a guest GPU address lookup that
  resolved to the native buffer. Resolution is not a native bind: emit
  `buffer_bind` only when a Project 6 bind is observed.
- `buffer_readback` (`queue_id`, `queue_kind`, `fence`, `bytes`) for a GPU
  readback. It is a GPU read use, but it is not a bind.
- `buffer_fence_completed` for every queue that uploaded or used the buffer:
  `queue_id` (optional, defaults to the fence queue) and `fence`. Record it
  when the host actually observes the queue fence value complete, once per
  observed milestone or at least once at or above each required value. Without
  it a trace is incomplete even when another queue later completed.
- `draw` and `command_list_submitted` frame, queue, and submission identities.
  The draw callback supplies the command-list pointer as an input but does not
  report it in `NonIndexedDrawObservation`.
- Present queue identity. `p6_rage_begin_present_v1` receives the queue pointer
  but `PresentObservation` does not report it.
- Present status classification. `original_hresult` alone does not distinguish
  a successful present from `DXGI_STATUS_OCCLUDED`; record `present_status`.
- The frame join from `PresentObservation.frame_token` to the draw and
  submission events. The host must attach the same token to all three events.

## Minimum first live run

Record one header with live provenance and at least one complete buffer chain
and one complete frame chain:

- `buffer_created`: `session_id`, `buffer_id`, `generation`, `resource`.
- `buffer_upload`: `queue_id`, `queue_kind`, `fence`.
- `buffer_synchronize`: only when upload and bind differ (required for the
  COPY-to-DIRECT case); `from_queue_id`, `to_queue_id`, `signal_fence`,
  `wait_fence`.
- `buffer_bind`: `queue_id`, `queue_kind`.
- `buffer_last_use`: `queue_id`, `fence`.
- `buffer_fence_completed`: one per queue that uploaded or used the buffer,
  with a value at or above that queue's highest recorded fence. The COMPUTE
  queue must appear here if the buffer was used on COMPUTE, even when DIRECT
  completed later.
- `buffer_release_requested`: the retirement callback event.
- `buffer_reclaimed`: `fence` observed after the release request.
- `draw`: `frame_id` (or `frame_token`), `queue_id`, `command_list_id`,
  `submission_id`.
- `command_list_submitted`: `frame_id`, `queue_id`, `command_list_id`,
  `submission_id`, `fence`.
- `present`: `frame_id`/`frame_token`, `queue_id`, `submission_id`,
  `present_status`, `original_hresult`.

Use the existing callback values directly where possible: map
`PresentObservation.frame_token` to `frame_id`, `BufferBinding.resource` to
`resource`, `BufferBinding.backing` to `backing`, and
`BufferBinding.gpu_address` to `gpu_address`. Map
`p6_rage_finish_buffer_retirement_v1` to `buffer_release_requested`; do not
emit `buffer_reclaimed` until the host has actually retired the native
resource through its fence path.

## Verification

Run without the Xbox dump or a GPU:

```powershell
python -m unittest discover -s tools/tests
```

Result on Windows, Python 3.13.9:

```text
Ran 27 tests in 0.302s
OK
```

Two regressions pinned against the previously accepted false verdicts:
`test_compute_timeline_requires_completion_evidence` (a later DIRECT
completion does not excuse an unfinished COMPUTE timeline) and
`test_cross_queue_wait_must_cover_producer_last_use` (signal `compute-q=1`
does not cover a producer last use at `compute-q=50`).
`test_cross_queue_consumer_must_complete_past_wait` and
`test_reclamation_must_follow_fence_completion` cover the consumer side.

The owned fixture also passes both paths:

```text
Project 6 renderer trace validation
origin: authored_fixture (fixture-complete-renderer-trace-v1)
verdict: COMPLETE
buffer lifecycle: COMPLETE (2 resources)
frame lifecycle: COMPLETE (1 frame)
```

Coverage includes resource ID reuse across generations, release without
reclamation, early reclamation, missing COPY-to-DIRECT synchronization, same
queue fence regression, cross-queue fence timelines, mismatched submission and
frame IDs, adjacent draw/present without a submission, failed and occluded
presents, missing fields, numeric callback identities, live/reference
provenance, malformed JSON, and unsupported schema.

## Recorder schema additions (branch `codex/one-buffer-recorder`)

The authored fixture reads back on DIRECT after the COPY upload and records
completion on both timelines. The generated-trace test verifies the same
resource generation throughout, checks the observed fences, and requires
the absence of a native bind, draw and present. PR #9 was retargeted after
PR #7 landed and is now integrated into main.

The recorder branch adds three buffer events without changing the required
lifecycle stages:

- `buffer_wait_observed`: `wait_kind` (`cpu` today), `queue_id`, `fence`.
  `wait_kind: "cpu"` contributes completion evidence for that fence queue.
- `buffer_resolve`: `gpu_address`, optional `queue_id`. Proof of address
  resolution only; it never satisfies `buffer_bind`.
- `buffer_readback`: `queue_id`, `queue_kind`, `fence`, optional `bytes` and
  `direction`. A GPU read use; it never satisfies `buffer_bind`.

On the recorder branch the validator tests total 32 and the authored WARP
recorder trace validates as `incomplete` with the single buffer missing
`buffer_bind` and no frame events, which is what that fixture actually
observed.

### Historical recorder branch verification (2026-11-30)

- Branch `codex/one-buffer-recorder`, PR #9 (draft, base
  `codex/windows-compat-host`).
- Verified code tip: `ae80d700851d95be411b68dc7f94f91c8103502e`; the handoff
  edit carrying this paragraph is documentation-only.
- Commands actually run: `python -m unittest discover -s tools/tests` ->
  **32 tests OK**; strict x64 MSVC Release `/W4 /WX /EHsc /GR` build; full
  CTest -> **29/29 passed**; validator on `renderer-trace-warp.jsonl` ->
  `verdict: INCOMPLETE`, buffer `INCOMPLETE` missing only `buffer_bind`, frame
  `INCOMPLETE (0 frames)`, exit `1`.
- CI on the verified tip: [run 46402474949](https://github.com/RNGMK0/Project-6/actions/runs/46402474949)
  and [run 46402464479](https://github.com/RNGMK0/Project-6/actions/runs/46402464479),
  both `warp` completed successfully. The live branch tip is
  `git rev-parse codex/one-buffer-recorder` and its runs are listed at
  https://github.com/RNGMK0/Project-6/actions?query=branch%3Acodex%2Fone-buffer-recorder.
- PR #9 is now merged. The next capture needs a game-created buffer and an
  observed Project 6 bind. Frame proof also requires a draw and present.

## Next integration action

Codex should emit the minimum fields above on the first capture, keep the
trace under an ignored `local/` path (synthetic or authorized data only), and
run:

```powershell
python tools/renderer_trace_validate.py local/renderer-trace.jsonl --json-out local/renderer-trace-result.json
```

Attach the JSON result and the exact missing-evidence paths to the integration
handoff. The validator is complete for the offline contract; the remaining
work is recorder provenance and live field population, not validator logic.

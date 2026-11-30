# HANDOFF_NATIVE_PRODUCTION.md

Branch `freebuff/native-production`, worktree `D:\Project 6\rhi-native-production`, based on
consolidated `main` `79a269e`. No merge, no force-push, no change to Codex's cooperative host.

This handoff publishes the interfaces ready for the cooperative host now. It does not claim any
live game buffer, draw or frame. Codex still owns XCL integration, live RAGE observation, engine ABI
and the first real game event.

## Ready for integration

### Adopt a runtime device (M2)

```cpp
ExternalDeviceContract contract{};
contract.device = native_device;          // ID3D12Device*, borrowed
contract.direct_queue = native_direct;    // ID3D12CommandQueue*, must be DIRECT
contract.copy_queue = native_copy;        // optional; nullptr => Project 6 creates one
contract.require_hardware = true;         // refuses a software adapter; no silent WARP fallback

auto device = project6::rhi::Device::adopt(project6::rhi::Adapter::Hardware, contract, options);
```

- One COM reference per object is taken for the adopted `Device`'s lifetime and released on
  destruction; the runtime keeps its own references and must not destroy the queue first.
- The adapter identity comes from `ID3D12Device::GetAdapterLuid()` and DXGI, never from a caller
  string. The queue is checked with `ID3D12DeviceChild::GetDevice` and `GetDesc().Type`, then both
  queues are probed with a real empty submission and a fence wait (5 s bound).
- Explicit `std::invalid_argument` for null objects, wrong queue type, foreign-device queue,
  non-matching adapter kind, or a required-hardware request on software.

### Record onto a runtime command list (M3)

```cpp
auto recording = device.create_external_recording(*engine_command_list);
const auto record = recording.bind_buffer_srv(buffer, /*root_parameter=*/0);
// or bind_buffer_cbv(buffer, root, offset, bytes) / bind_buffer_uav(...)
engine_command_list->Close();
const auto receipt = recording.submit();
```

- The list must belong to the adopted device, must already have its root signature bound, and must
  be closed before `submit`.
- `root_parameter` must be below 64. The caller asserts the root parameter is a root descriptor of
  the matching kind; descriptor tables are not handled by this API yet (M9).
- CBV offsets must be 256-byte aligned; SRV/UAV offsets 4-byte aligned. The buffer must belong to
  this `Device`. A COMMON-to-required-state barrier is recorded automatically.
- `submit` executes on the device's DIRECT queue and signals its real fence. COPY work the buffer
  still depends on is handled with a GPU-side `Wait` on the actual COPY fence value.

### Receipts and completion (M4)

```cpp
const auto receipt = recording.submit();
receipt.submission_id;   // monotonic
receipt.fence_value;     // actual value signalled on the DIRECT queue
receipt.device_luid;     // adopted device identity
receipt.queue_identity;  // "direct-0"
receipt.resources;       // resource_id, generation, gpu_address, bytes

device.wait_fence(receipt.fence_value);
device.submission_complete(receipt.submission_id);  // true only after the fence completed
```

Recording is not execution evidence. Only `submit` creates a receipt, and only the fence makes it
complete. There is no draw/pixel claim in this receipt.

### Lifetime (M5)

Recorded and submitted buffers are retained, including their heap allocation, until the submission
fence completes. Releasing the `Buffer` before submission is safe; the submission keeps it alive.
`ExternalRecording::abandon()` drops protection and refuses submission: never execute an abandoned
list.

### Queue synchronization (M6)

`device.queue_sync_stats()` returns real per-direction wait counts and the fence values waited on,
plus submitted/completed values for both queues. `Device` currently owns/accepts DIRECT and COPY
queues only; COMPUTE is not implemented.

## Verification actually run

```text
strict x64 MSVC Release, /W4 /WX /EHsc /GR : clean
ctest --test-dir build-native -C Release    : 32/32 passed
python -m unittest discover -s tools/tests  : 32 tests OK
rhi_native_device_test.exe                  : WARP adoption passed
rhi_external_commands_test.exe              : passed, COPY->DIRECT wait exercised
```

## Known unsupported cases

- No descriptor tables, compute root bindings, draws, render targets, PSOs or viewports yet
  (M9/M11/M12); the external contract is buffer root descriptors only.
- An arbitrary root signature cannot be inspected; the caller's declared binding kind is trusted.
- A command list's open/closed state cannot be queried; submitting an open list is caller error.
- The D3D12 WARP runtime reuses one device object, so the foreign-device negative test is exercised
  only on a configuration that produces distinct devices (hardware).
- Live game provenance is Codex's workstream. Nothing here marks a trace as game-originated.

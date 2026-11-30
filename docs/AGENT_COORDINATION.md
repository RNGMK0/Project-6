# Integration and backend coordination

Integration owns the build identity gate, `sga`/`grc` ABI, loading and
presentation lifecycle, compact root signatures, shader translation and the
bridge from engine operations. Freebuff owns the allocator, staging and
residency policies, descriptor infrastructure and native cache optimization.
Share contracts in this file before changing the bridge, allocator or binding
interfaces across both worktrees.

At `259699f`, integration consumes `ScarlettRhiBridge` resource IDs,
`GuestCpuAddress` and `GuestGpuAddress`, XMem arena configuration and its
existing fence retirement API. There is no new allocator requirement. A live
descriptor handoff still needs the verified register space, parameter index,
visibility, access type, and last-use fence. A live PSO handoff needs the
translated shader and root digests, render-target formats, sample count and
the original engine pipeline state. Establish these from a captured call
before adapting Freebuff's interfaces.

Resource pairing needs a successful original initializer, its verified
storage extent and a lifetime identity in addition to any guest address.
The bridge's address lookups resolve the latest registration. Scheduling
retirement of a previous resource ID preserves the current lookup and
retains the retired native handle through the existing fence path.
`ScarlettRhiBridge::create_observed_buffer` uses the backend's existing buffer
and staging paths. Its original object, resource, and address keys are supplied
by the integration layer. The new entry stores no CPU shadow and needs no new
allocator or GPU virtual-address translation.

## Shared RTX lease

Both worktrees can invoke the same wrapper by absolute path. Use it for
hardware validation, game launches and performance measurements. Run the child
in the foreground so the lease covers its full process lifetime.

```powershell
& 'D:\Project 6\rhi-integration\tools\with-gpu-lock.ps1' `
    'D:\Project 6\rhi-integration\build-strict\Release\p6_scarlett_abi_test.exe' `
    --hardware --validate
```

The lease is an exclusive open handle to
`%LOCALAPPDATA%\Project6\gpu-hardware-validation.lock`. Exit 75 means another
process holds the lease. Continue offline research, builds and WARP tests
while the lease is busy. The file remains after release. The open handle is
the ownership signal, including when a PowerShell process exits unexpectedly.
For sessions started before the wrapper was adopted, check for active hardware
work before acquiring the lease.

Integration branch and milestone checks are recorded in
[HANDOFF_INTEGRATION.md](../HANDOFF_INTEGRATION.md) and
[PR #5](https://github.com/RNGMK0/Project-6/pull/5).

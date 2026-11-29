# RAGE runtime diagnostics

`project6_rage_runtime.dll` is an explicit, read-only diagnostic entry point.
It has no dependency on the D3D12 backend. The file probe checks the exact
AMD64 image's size, PE identity, and SHA-256 before checking 20 code entries
against the x64 exception table and eight renderer storage locations against
the writable image section. The mapped-image probe also compares the first
12 bytes of each entry with the pinned file. It accepts relocation of the
mapped header's image base. Security-sensitive startup and import resolution
remain the responsibility of the authorized host.

```powershell
cmake -S . -B build-strict -A x64 -DCMAKE_CXX_FLAGS="/W4 /WX /EHsc /GR"
cmake --build build-strict --config Release --parallel
ctest --test-dir build-strict -C Release --output-on-failure
.\build-strict\Release\p6_rage_probe.exe --map-image 'D:\path\to\game_scarlett_master.exe'
```

The CLI maps the file read-only with `SEC_IMAGE_NO_EXECUTE`. It runs no title
entry point or TLS callbacks. `p6_rage_probe_current_process_v1` is for a host
where the main process module is the verified title. A reference host that
maps the title as a secondary image can pass its image base to the cooperative session API.
[Windows image mapping](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-createfilemappingw)

The host opens `p6_rage_open_passive_session_v1` with the explicit image base
and pinned original file. Registration verifies the static `CALL` instructions,
targets, and mapped bytes at the two draw sites. During a callback on the owning
render thread, `p6_rage_observe_draw_v1` accepts the original return address
and reports the dirty mask, topology, shading rates, and pointer presence.
The observer reads the inline fields without following guest pointers. The
host ends callbacks before closing the session or unmapping the title.

Run `p6_rage_observation_test.exe <exact-title-image>` to test both return
addresses with authored contexts and a non-executing image mapping. CTest also
checks that an unrelated executable is denied. A live observation still needs
a callback from an authorized offline session.

## Verified static call contracts

- Draw call sites `0x248cf0c` and `0x248cf36` pass the outer `RenderCtx` in
  RCX and a dirty-bit mask in RDX to `0x32520` and `0x32130`, respectively.
- Calls `0x3254f` and `0x32163` pass `ctx + 0x12780` to `0x188430`.
  The callee subtracts that offset to recover the outer context. It stores
  the list pointer at `ctx + 0x127c8` and its record at `ctx + 0x127d0`.
  The observed tail chain leaves `0xffffffffff` in RAX. The callers reload
  the field and the source-level return declaration remains unknown.
- The root binder reads the descriptor base at `0x75e73b0`. The flush checks
  the slot bound at `0xa943ab8` and looks up state through the table at
  `0xa943ac0` if `ctx + 0x1220c` enables tracking. These globals are in the
  zero-filled writable section tail and acquire their values at runtime.

The title imports console graphics, memory, and other platform providers at
startup. Observational mode can verify code placement without asserting that
Windows can initialize those imports. The first live milestone is one observed
operation in an authorized offline host, with provenance, typed arguments, and
observed return behavior before bridge replacement.

## Resource creation checks

The buffer and texture creation entries receive the object in RCX and the
nullable initializer in RDX. The verified callers use AL. The paired buffer
observer verifies `0x4ec5491` through tail thunk `0x4ec54f0` to `0x006dc20` on
session registration. At entry, the selected call site supplies an initializer
with no copy source or copy length, the existing backing pointer, and the
unrounded backing extent. At return, `0x4ec5496` tests AL directly.

A cooperative host calls `p6_rage_begin_buffer_v1` with the original inputs
and uses the invocation ID in `p6_rage_finish_buffer_v1` on the same thread,
before the original caller resumes. Cancel the invocation if the engine call
unwinds. The observer checks `AL` first, then reports the backing and resource
presence for a success. Usage bit `0x04` at `+0x0e` identifies the CBV branch,
and ownership bit `0x04` at `+0x10` controls release of the backing at `+0x18`.
The destructor releases the resource and clears `+0x20`. Address identities,
backing contents, and native resource routing require a follow-up host contract.

For a title build owned by the tester, the existing observation test also
exercises this paired callback with authored inputs and the exact non-executing
image. It covers resource-bearing, backing-only and failed returns, strict
caller provenance, and cross-thread rejection.

Texture creation can return success while adopting a preexisting resource or
publishing backing without a resource. Capture the branch, observed resource,
and backing bounds before routing the event into the bridge. Use a single-layer,
single-sampled 2D texture before adding more complex resource types.

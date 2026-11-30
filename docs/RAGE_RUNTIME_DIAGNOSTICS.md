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
The destructor releases the resource and clears `+0x20`. The passive API
reports pointer presence. The opt-in route below receives the opaque identities.

For a title build owned by the tester, the existing observation test also
exercises this paired callback with authored inputs and the exact non-executing
image. It covers resource-bearing, backing-only and failed returns, strict
caller provenance, and cross-thread rejection.

### Opt-in native buffer pairing

The original release helper at `0x4fafdb0` runs before base object teardown.
The mapped build gate verifies its unwind range and its leaf tail thunk at
`0x4fafda0`. Four verified caller returns follow calls into this thunk:

| Call site | Return | Caller behavior |
| --- | --- | --- |
| `0x4fafd7f` | `0x4fafd84` | Buffer destructor before base teardown |
| `0x1b4da37` | `0x1b4da3c` | Embedded context cleanup |
| `0x24736e8` | `0x24736ed` | Non-texture branch of bulk teardown |
| `0x2496d42` | `0x2496d47` | Release before reinitializing the same object |

The retirement observer records the resource and backing identities before
release. It verifies that `+0x20` is cleared before the caller resumes. The
callers ignore the return register. The selected call can run before a base
teardown or reinitialization that invalidates the original object contents.
Direct stack-record releases at `0x24849ce` and `0x248b78e` still need a
verified object association.

An authorized host can opt in to `BufferRouting` after opening a verified
passive session and a Scarlett bridge. Call `p6_rage_begin_buffer_v1` at the
original creation call. After it returns, pass its ticket and AL to
`BufferRouting::finish_creation` with the copied backing bytes and the original
backing address. The original identities come from the same verified return
snapshot. The host owns the copy and protects the backing lifetime during it.
The route accepts successful resource-bearing results with usage flags zero
and a complete snapshot. This path excludes CBV descriptors, UAV flags, and
cases where the resource width is padded beyond the backing allocation.

The bridge uploads the snapshot to a native buffer and records independent
guest CPU and GPU keys. Wrap a supported original release with
`BufferRouting::begin_retirement` and `finish_retirement`, passing the native
last-use fence. The ticket ties release to the native resource generation
observed at entry. Use the existing bridge fence poll to reclaim the allocation
after the fence is complete. The integration leaves original engine memory and
objects untouched. Keep the passive session and bridge live for the callback
interval. Handle backend C++ errors at the host callback boundary.

Texture creation can return success while adopting a preexisting resource or
publishing backing without a resource. Capture the branch, observed resource,
and backing bounds before routing the event into the bridge. Use a single-layer,
single-sampled 2D texture before adding more complex resource types.

## Nonindexed draw dispatch

The exact `[0x0bfa70, 0x0bffc9)` RAGE routine retains its incoming context and
draw arguments, flushes state, and can emit `DrawInstanced` at `0x0bff03`.
At this instruction RSI is the original context, RCX is the command list,
EDX is vertex count, R8D is instance count and R9D is the starting vertex.
The caller writes starting instance zero to `[rsp+0x20]` and ignores the
return value. The command list was selected from `RenderCtx+0x127c8`.

`p6_rage_observe_nonindexed_draw_v1` verifies the dispatch site and matches
the captured list against the same context snapshot. It records the exact
vertex range and topology metadata without opening any object. Another path
in the same routine writes five dwords at `0x0bff9a..0x0bffa7` and publishes
the updated cursor at `0x0bffb2`. The inline callback takes RSI (context),
RDI (command list) and RAX (next cursor) before publication. It checks the
original list cursor at `+0x18` against its write threshold at `+0x28` and
validates the five dwords: command header, instance count, vertex count,
start vertex and start instance zero. It accepts the two observed command
headers `0x4003c300` and `0x4003e600`. Both callback paths still need live
association with a particular pipeline and bound vertex resource.

The graphics root binder has a shared SRV step at `0x03230e`, before its
vtable call at `0x032321` or inline packet publication at `0x032388`. For the
first SRV at root parameter zero, `p6_rage_observe_first_graphics_root_srv_v1`
cross-checks the captured R8 address with `RenderCtx+0xda40` and the original
list with `RenderCtx+0x127c8`. The WARP routing fixture resolves the observed
guest GPU address to the native buffer created through the paired callback.
The active pipeline supplies shader register and space semantics. The
address lookup covers exact registered buffer bases.

## Present worker observation

The worker at `0x2481e90` passes its queue in RCX, plane count in EDX, stack
plane array in R8 and outer parameters in R9 to `PresentX` at `0x24824c1`.
The signed HRESULT is consumed at `0x24824c7`. Its plane builder uses the
active frame token at `0x75e0e88` and borrows the resource array from its
opcode record. The first observer accepts one plane with one resource.

`p6_rage_begin_present_v1` copies the frame token, color space and flags before
the call. `p6_rage_finish_present_v1` pairs the original signed HRESULT with
that snapshot on the same thread. The exact image's call setup and return
consumer are verified, and the borrowed object is left untouched. A positive
or zero HRESULT alone does not show that the frame reached scanout.

The worker's `ExecuteCommandLists2X` call at `0x24821dd` also carries the
frame token. Its optional fence signal at `0x2482608` is a separate event.
Join those events by observed queue lifetimes and ordering before attributing
GPU completion or display updates to a frame.

Historical VIctory `run-28dd71e7` records frame 4 entering its present wrapper
and saving a capture. The runtime observer is verified with authored metadata
and the exact non-executing image mapping. Live Project 6 events require an
authorized running host.

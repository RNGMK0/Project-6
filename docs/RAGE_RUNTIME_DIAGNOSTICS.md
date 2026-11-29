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
maps the title as a secondary image needs a cooperative module entry point.
[Windows image mapping](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-createfilemappingw)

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

# Consolidated Project 6 foundation

The consolidated code baseline on `main` is
`07247fc5b6be5a7943edb016cb793a26951d1e8a`. The merges used two-parent
commits, preserving the original development histories.

| Merge order | Main commit | Verification |
| --- | --- | --- |
| [#10 Deferred mip retirement](https://github.com/RNGMK0/Project-6/pull/10) | `4009a33` | Strict Release, 23/23 CTests and 27/27 Python tests. RTX memory validation passed. The 12-round benchmark reclaimed 4,718,592 bytes with zero full queue drains and a 0.0039 ms median. [Main CI](https://github.com/RNGMK0/Project-6/actions/runs/46446613587) |
| [#7 Windows diagnostics](https://github.com/RNGMK0/Project-6/pull/7) | `e14362c` | Strict Release, 28/28 CTests and 27/27 Python tests. The pinned-image census reproduced 587 imports, including 37 unresolved. [Main CI](https://github.com/RNGMK0/Project-6/actions/runs/46447321961) |
| [#9 Authored recorder](https://github.com/RNGMK0/Project-6/pull/9) | `07247fc` | Retargeted to `main` at `e14362c` and validated head `ab6728b`. Strict Release, 30/30 CTests and 32/32 Python tests. The merged source tree matches the tested head. [Retargeted PR CI](https://github.com/RNGMK0/Project-6/actions/runs/46447892484) |

The strict configuration used x64 MSVC 19.44 Release with
`/W4 /WX /EHsc /GR`. Hardware validation on the RTX 3050 Laptop GPU used
`tools/with-gpu-lock.ps1` and passed correctness and persistent cache repair,
the memory manager, transfer round-trip, texture replay, Scarlett ABI, and
hidden presentation. The five-second soak completed 1,156 streaming cycles.
The eviction benchmark ran 12 rounds with zero full queue drains, 4,718,592
bytes reclaimed and a 0.0057 ms median.

The generated authored trace records COPY upload and completion, address
resolution, DIRECT readback, and fenced retirement. It correctly reports an
incomplete buffer at native bind and zero frame events. Negative variations
with the wrong queue, address, or generation were rejected. XCL diagnostics
and title test data remain separate.

## Resume from the consolidated baseline

Configure a separate build directory and keep the RTX lease for hardware
commands.

```powershell
git fetch origin
git worktree add --detach ..\p6-main-check 07247fc
Set-Location ..\p6-main-check
cmake -S . -B build-main -A x64 '-DCMAKE_CXX_FLAGS=/W4 /WX /EHsc /GR'
cmake --build build-main --config Release --parallel
ctest --test-dir build-main -C Release --output-on-failure
python -m unittest discover -s tools/tests
python tools/tests/check_warp_recorder.py build-main/renderer-trace-warp.jsonl
pwsh -NoProfile -File tools/with-gpu-lock.ps1 ./build-main/Release/rhi_memory_manager_test.exe --hardware --validate
```

Keep cooperative host commit `87d485d` isolated on
`repair/cooperative-native-lifetime`. Its live trace contained only a
header. The next acceptance event remains a genuine game-created buffer
through upload, bind, and fence-gated retirement on Project 6's renderer.
[Experimental host handoff](https://github.com/RNGMK0/Project-6/blob/87d485d/HANDOFF_COOPERATIVE_HOST.md)

# Project 6 PR delivery

The merge-ready foundation is `1eb5ca7e6c28c5a8a51ea6f9bfd03a2ffe9b2b54`,
based on main `ea473307ce7db3695862fcd32b073a5fc6d08a8a`. Merge commits retain
all three delivered heads. The separately tested cooperative host is on
`repair/cooperative-native-lifetime`.

| PR | Delivered head | Status |
| --- | --- | --- |
| [#10 deferred mip retirement](https://github.com/RNGMK0/Project-6/pull/10) | `a5c0c24` | Ready for review. Strict Release 23/23 CTests and 27/27 validator tests. RTX 12 rounds, zero full drains, 4,718,592 bytes reclaimed. [Windows CI](https://github.com/RNGMK0/Project-6/actions/runs/46443120923) |
| [#7 Windows diagnostics](https://github.com/RNGMK0/Project-6/pull/7) | `c36e006` | Ready for review. Strict Release 28/28 CTests and 27/27 validator tests. Exact title census reproduced 587 imports, and the stored XCL hardware report confirmed 1,361 XCL presents. Guest binding remains open. [Windows CI](https://github.com/RNGMK0/Project-6/actions/runs/46442864497) |
| [#9 authored recorder](https://github.com/RNGMK0/Project-6/pull/9) | `e82cee7` | Stacked on #7 until it reaches main. Strict Release 30/30 CTests and 32/32 validator tests. Its generated authored trace preserves one generation and reports the missing bind and zero frames. [Strict Windows and Python CI](https://github.com/RNGMK0/Project-6/actions/runs/46443367556) |

The three-way foundation passed a fresh x64 MSVC 19.44 Release configuration
with `/W4 /WX /EHsc /GR`, 30/30 CTests and 32/32 validator tests. The RTX 3050
Laptop lease covered correctness and disk cache repair, memory and streaming,
transfer round-trip, texture replay, Scarlett ABI and hidden presentation.
The five-second soak completed 950 cycles. The 12-round eviction test reported
zero queue drains, 4,718,592 reclaimed bytes and 0.0032 ms median eviction.

The separate combined cooperative tree at `fa3b549` includes the same
foundation plus checked native bind ownership, per-buffer COPY receipts,
retirement by original generation, negative fixtures, and an in-range
experimental hook relay. It passed 35/35 CTests and 33/33 validator tests.
An offline create-only XCL run attached successfully with the relay installed,
and XCL presented 611 times. Its Project 6 trace contained only the header.
The active game buffer creation boundary remains open. Keep the host out of
the foundation merge.

## Resume

Wait for maintainer approval, then land #10 and #7 using merge commits.
After #7 lands, refresh the refs and verify its head is in main before
retargeting #9 in GitHub.

```powershell
git fetch origin
git merge-base --is-ancestor c36e006ec5f0551fb46c9090ae6b2a1d3faf0b16 origin/main
```

After retargeting #9, run strict Windows CI on the new base and verify the
generated trace still reports one incomplete buffer and zero frames.
The experimental host's next action is in its `HANDOFF_COOPERATIVE_HOST.md`.

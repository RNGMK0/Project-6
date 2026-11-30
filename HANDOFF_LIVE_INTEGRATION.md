# Live RAGE integration handoff

The branch starts at consolidated main `79a269e` and includes the
experimental cooperative host at `87d485d`. The local title hash matches
`E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993`.
The prior create-only run installed its relay and attached, and XCL
reported 611 presents. Project 6's trace contained only the header. The
hooked creation call at RVA `0x4ec5491` emitted no observations.

The continuation passed a fresh x64 MSVC Release build with
`/W4 /WX /EHsc /GR`, 35/35 CTests and 33/33 Python tests. Under the shared
RTX 3050 Laptop lease, correctness, memory, transfer, texture replay,
Scarlett ABI, hidden presentation, and cooperative binding and lifetime
regressions passed. The authored RTX trace proves one fixture buffer
lifecycle and contains zero frames.

## Observed title creation path

The source observer on XCL `d52ff48` ran the pinned title offline with the
shared GPU lease. The first observed buffer was 182,452,224 bytes through
`CreatePlacedResourceX` slot 133 at call RVA `0x1e8684c`, return
`0x1e86853`. The same route later returned several smaller buffers through
call `0x006dd85`, return `0x006dd8b`, inside `0x006dc20`. The smallest
observed request there was 16 bytes. Static disassembly verified both
original calls through vtable offset `0x428`.

The observer also recorded the title creating one DIRECT, four COMPUTE,
and one COPY queue on the same XCL device pointer. The first DIRECT return
was `0x247878d`; the COPY return was `0x1e6c2f2`. The source observer
records returned resource and device pointers, the requested address and
descriptor width, success HRESULT, and the title return RVA. This proves
which title code requested the resources. Backing lifetime, producer
identity, COM identity, and the eventual graphics consumer require
additional evidence. No Project 6 native resource was routed in this run.

The observer reserves at most 128 records for each of five routes.
Successful calls publish into fixed slots. A writer thread flushes each
available batch on its 100 ms poll. The producer performs no file writes
or GPU waits. Abrupt exit can lose the last unflushed records.

The paired runs used the same XCL executable, on-demand shaders, and
XCL activity logging. First present was 5.644 s with observation disabled
and 20.445 s with it enabled. Two steady baseline samples had 62 and 61
presents. The first three steady enabled samples had 59, 59 and 61.
The enabled run stalled during startup before steady rendering. This
pair does not establish the observer's cost independently of startup
variability. Both ended by normal window close. XCL reported 786 and 696
presents respectively.

### Reproduce the source observer

Apply `tools/xcl/p6_live_rhi_observation.patch` to a separate clean XCL
checkout at `d52ff48`. The patch is for XCL under its upstream GPL terms.
Build with `cargo +stable-x86_64-pc-windows-msvc build --locked --release --bin xcl`.
From this repository, with absolute local paths in the three variables,
run:

```powershell
pwsh -NoProfile -File tools/with-gpu-lock.ps1 (Get-Command pwsh).Source -NoProfile -File tools/xcl/run_live_observation.ps1 -Xcl $xcl -Title $title -EvidenceDir $evidence -Observe
$capture = Get-ChildItem -LiteralPath $evidence -Recurse -Filter p6-xcl-observation.jsonl -File | Select-Object -First 1
python tools/xcl/summarize_live_observation.py $capture.FullName
```

Use a fresh evidence directory outside the dump. Close the XCL window
normally once the required activity is observed. Keep the raw observations
and any XCL frame captures local.

## Production backend coordination

Freebuff owns `D:\Project 6\rhi-native-production` and its native
interoperability work. The integration needs a borrowed or retained native
D3D12 device, compatible queues, the active native list for the observed
engine operation, resource creation and upload on that device, and a
submission receipt naming the exact queue, fence and value. Verify the
device match using COM identity. Treat wrapper pointers, guest CPU backing,
guest GPU addresses and native handles as separate identities.

The integration will supply the title site and object generation, the
observed backing span and producer, and the call or recording boundary
where the running title consumes the replacement. Prefer the existing
procedure in Freebuff's handoff once it is published.

See [mission checklist](MISSION_LIVE_INTEGRATION.md) and
[cooperative host evidence](HANDOFF_COOPERATIVE_HOST.md).

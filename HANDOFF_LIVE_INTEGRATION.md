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

Use the independent source checkout of pinned XCL for live observation.
The active creation path must be corroborated by the title's return RVA,
returned resource, and original descriptor. Keep raw observations local.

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

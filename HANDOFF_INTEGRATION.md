# Native RAGE integration handoff

Work in `D:\Project 6\rhi-integration` on `rage-native-integration`.
Freebuff owns `D:\Project 6\rhi`. The current foundation is `259699f`, which
includes XMem G1–G3. Keep the draft PR pointed at `rhi-replacement` while PR #4
is open. Review and fetch the shared branch before each integration round.
[Integration PR #5](https://github.com/RNGMK0/Project-6/pull/5)

## Verified so far

- `7e00600` adds a passive Windows runtime probe. The pinned title matched the
  exact SHA-256, 20 x64 entry ranges, eight writable renderer locations and all
  20 entry prefixes in a non-executing image map. The probe rejects unrelated
  processes. The verified command-list helper publishes through `RenderCtx`.
- `5ff50bf` decodes compact `PRIV` direct parameters and serializes desktop
  D3D12 root signatures. All ten original direct signatures round-tripped.
  Desktop DXC rejected their accompanying four-byte LLVM placeholders.
- Use the shared hardware-test wrapper for all RTX activity. It passed
  two-process contention, nonzero exit forwarding and reacquisition tests.
  The Scarlett ABI test passed on RTX 3050 Laptop with GPU validation enabled.
  [Coordination](docs/AGENT_COORDINATION.md)
- The XDAT extractor now reaches bounded native code bytes. One exact
  `32_R` pixel variant lowers through SDK DXC to desktop `ps_6_0`. On WARP,
  its translated original root signature and authored geometry produced
  bit-exact `-2.5`, `0.125`, and `1.75` readbacks. All 19 strict CTests passed.
  [Native shader bring-up](docs/NATIVE_SHADER_BRINGUP.md)

## Next integration proof

Capture a typed engine-originated event from a verified offline host, and
verify the trace-linked UInt32 sibling shader against its recorded PSO.
Historical VIctory logs establish reference behavior. Inspected local
launchers register a synthetic active-license provider. A fresh title
session needs an entitlement-preserving offline host. Production resource
routing, general shader lowering and the first genuine title frame remain open.

# Live RAGE integration checklist

Worktree `D:\Project 6\rhi-live-rage`, branch
`codex/live-rage-integration`. Main baseline `79a269e`. The merge from
`87d485d` carries the experimental cooperative host and preserves its
history.

- [x] M1 Bring forward the host and verify strict CTest and Python suites.
- [ ] M2 Identify live title buffer creation and queue entry points.
- [ ] M3 Capture bounded observations and quantify the overhead.
- [ ] M4 Verify the native device and queue identities with the production backend.
- [ ] M5 Identify one original resource and its producer and backing lifetime.
- [ ] M6 Upload the same bytes with an observed COPY receipt.
- [ ] M7 Bind the resource on the original engine command list.
- [ ] M8 Verify one complete live resource lifecycle and fence-gated retirement.
- [ ] M9 Identify and reconstruct the selected original shader variants.
- [ ] M10 Reproduce the original draw's pipeline state and bindings.
- [ ] M11 Verify an engine-originated draw using a Project 6 resource.
- [ ] M12 Verify a matching draw, submission, and present for one frame.
- [ ] M13 Expand the verified live resource types.
- [ ] M14 Connect texture streaming and verify visible scene correctness.
- [ ] M15 Address Windows provider failures demonstrated by live evidence.
- [ ] M16 Measure stability, resource pressure, and frame timing.
- [ ] M17 Bring in verified Freebuff production interfaces.
- [ ] M18 Run the full integration validation and record the results.

See [live integration handoff](HANDOFF_LIVE_INTEGRATION.md) for the exact
checkpoint. The first acceptance event is one complete original buffer
lifecycle. The authored fixtures and XCL presentation counters establish
earlier checkpoints.

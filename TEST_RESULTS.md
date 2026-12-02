# Project 6 — Live & Automated Test Results

Hardware: Windows 11 · Intel Core i7-13720H · NVIDIA RTX 3050 Laptop (4 GB VRAM, `3,367 MB` DXGI L1 budget) · 16 GB RAM (`7,384 MB` DXGI L0 budget).
Pinned offline title: `game_scarlett_master.exe` (SHA-256 `E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993`).

| Run ID | Date (UTC) | Config / Key Change | Peak L1 (MB) | Peak L0 (MB) | Peak PSOs | Peak Draws/2s | World Entered | World Visible | Outcome / Root Cause |
| --- | --- | --- | ---: | ---: | ---: | ---: | :---: | :---: | --- |
| `live-save-world-1` | 2026-12-01 | Fixed caps `256/128`, `XCL_SPLIT_WHOLE=0`, staged save | 3,458 | 5,939 | 1,295 | 541 | Yes | No | `0x887A0005` on frame 1 (DRED VA `0x0`, no breadcrumbs) |
| `live-save-world-2` | 2026-12-01 | Fixed caps `768/384`, `XCL_SPLIT_SCRATCH=96/128`, staged save | 4,653 | 5,690 | 1,202 | 3,696 | Yes (~20 f) | No | `0x887A0005` after ~20 world frames; `sparse upload 3,064 ms` |
| `live-adaptive-detached-menu-20261202-104647` | 2026-12-02 | Adaptive budget (`18%` headroom), detached menu run | 3,005 | 3,680 | 16 | 2,124 | **No** | No | Survived 81,000+ presents (`0` device removal) but stayed at `3 draws/f` (never entered world) |
| `auto-adaptive-diag-1` | 2026-12-02 | Automated harness `8b88ffa`, adaptive `18%` headroom, `XCL_SPLIT_WHOLE=1`, staged save | 4,929 | 4,934 | 1,229 | 2,220 | Yes | No | `0x887A0005`; `+1,739 MB` L1 surge during world PSO wave; `799` `DispatchMesh` skipped at `192 MiB` |
| `auto-adaptive-diag-2` | 2026-12-02 | Adaptive **45% (`1,515 MiB`) L1 headroom**, `XCL_SPLIT_WHOLE=0`, `XCL_TWO_PASS_MB=256`, manual save `SARC0000` only | 4,280 | 5,463 | 1,324 | 1,391 | Yes | No | `-649 MB` peak L1 vs diag-1; `0x887A0005` at frames `31072..31077` |
| `auto-newgame-1` | 2026-12-02 | Fresh **New Game** (no staged save), adaptive 45% headroom | **3,349** | 5,255 | 1,293 | 3,101 | Yes | No | **L1 stayed below 3,367 MB DXGI budget**; still hit `0x887A0005` right after `depth UAV twin #315` + `slow pre-submit refresh 1,652 ms` |
| `auto-newgame-ab-1` | 2026-12-02 | Fresh New Game, `--gpu-times 1,600` | **3,510** | 5,263 | 1,260 | 2,849 | Yes | No | Reproduced exact same 5-line crash sequence at `depth UAV twin #315` -> `0x887A0005` |
| `auto-newgame-debug-1` | 2026-12-02 | Fresh New Game + `-D3D12Debug` | 3,315 | 5,292 | 301 | 2,720 | Yes | No | Caught NULL `SetPipelineState(0)` crash (`0xc0000005` in `D3D12Core.dll+0x20a73a` via `real.rs:11434`); 0 fatal D3D12 validation errors before 301 PSOs |
| `auto-newgame-debug-2` | 2026-12-02 | Fresh New Game + `-D3D12Debug` + `bind_pipeline_exact` NULL guard | *Running* | *Running* | *Running* | *Running* | *In progress* | *In progress* | Isolating exact D3D12 error or GPU hang at `depth UAV twin #315` / 1,293 PSOs |

## Unit & Regression Suites (Latest)
- Strict x64 MSVC Release CTest: **41/41 PASS** (WARP)
- Python test suite (`tools/tests/test_*.py`, including `test_p6_visual_verify.py`): **41/41 PASS**
- XCL `gpu_budget` MSVC unit tests: **5/5 PASS**

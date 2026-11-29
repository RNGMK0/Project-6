# Graphics Correctness Analysis & Verification Plan

This document analyzes the exact causes of black textures, missing geometry, and rendering corruption observed in `victory-azter` / `victory-3050-texfix` / `cool_fox` reference runs, explicitly distinguishing **reference observations** from **behavior exercised by Project 6 tests**.

---

## 1. Root Causes of Black Textures & Corruptions (Observed Reference Issues)

### 1.1 Placed Mip-Truncated Textures & RDNA2 Mip-Tail-First Packing
- **Reference Observation (`victory-formats/src/texture.rs`, `victory-gpu/src/tiles.rs`)**:
  On Scarlett (`xg_xs.h`), RDNA2 tiled textures lay out **the mip tail at offset `0`** and **`mip 0` last** (`XG_MIPLEVEL_LAYOUT::OffsetBytes`). Because smaller mips sit at the start of the virtual range, the title frequently commits memory only for `[first_mip .. mip_count - 1]` and places *other* resources into the unmapped `mip 0..first_mip - 1` address space.
- **Failure Mode**: If a host renderer creates a full-chain texture and allows shaders to sample `mip 0` (either unbacked/zeroed tiles or aliased bytes from an adjacent resource), geometry renders **solid black** or corrupted blocks. Worse, backing full chains eagerly overflows 4 GB VRAM on RTX 3050.
- **Project 6 Design & Mitigation**:
  - Implement exact XG RDNA2 (`LINEAR`, `256B_S/D`, `4KB_S/D`, `64KB_S/D`) layout and mip-tail calculation in `include/project6/xbox_texture_layout.hpp`.
  - Expose resident mip-clamping (`MostDetailedMip` = `first_resident_mip`) on texture SRVs in Project 6's D3D12 backend so shaders only sample uploaded mips until higher mips become resident.

### 1.2 One-Shot Decoration / Skin Bakes Sampling Unready Neutral Textures
- **Reference Observation (`victory-3050-texfix/crates/victory-gpu/src/draw.rs:2644-2754`)**:
  When texture uploads are deferred asynchronously behind a dummy 1x1 zero/neutral fallback texture, one-shot composite passes (skin decals, dynamic character/vehicle bakes) sample the neutral fallback once and **permanently bake black/blotched surfaces** for the rest of the session.
- **Project 6 Design & Mitigation**:
  - Replacing `0x193de10` / `0x4dbce00` directly at the engine boundary lets uploads execute deterministically *before* the draw/dispatch whose barrier tracker marks the texture `SHADER_RESOURCE` (`0x4dbce00`), guaranteeing source textures are resident and transitioned prior to first bake read.

### 1.3 Cross-Format Virtual Address Aliasing
- **Reference Observation (`cool_fox/safe-run-error.log:2065-2084`, `victory-gpu/src/texture.rs:251-348`)**:
  Logged repeatedly in reference traces:
  `view placed in the memory of a texture the host writes, in another format ... width=1280 height=720 written_as=42 read_as=67` (`DXGI_FORMAT 42` = `R32_TYPELESS` vs `67` = `R9G9B9E5_SHAREDEXP`).
- **Failure Mode**: PC D3D12 forbids creating `R9G9B9E5_SHAREDEXP` SRVs on non-compatible typeless/RT resources via naive placed aliasing. Dropping or mis-aliasing the view leaves post-process/lighting textures black.
- **Project 6 Design & Mitigation**:
  - Maintain explicit guest-to-host resource separation (`GuestGpuVa` -> `HostResource`) and detect format reinterpretation between writer format and reader view format, bridging either via castable typeless formats (where D3D12 permits) or an explicit host copy-buffer reinterpretation pass (`CopyTextureRegion` -> buffer -> `CopyTextureRegion`).

### 1.4 Depth + UAV Simultaneous Binding & Dual-Plane Depth/Stencil
- **Reference Observation (`victory-gpu/src/resource.rs:327-592`, `victory-formats/src/texture.rs:831-932`)**:
  Scarlett permits a single resource with `ALLOW_DEPTH_STENCIL | ALLOW_UNORDERED_ACCESS` (e.g., tiled compute classification writing depth and stencil planes in one surface, stored as two separate planes in XG). Windows D3D12 strictly prohibits `ALLOW_DEPTH_STENCIL | ALLOW_UNORDERED_ACCESS` together.
- **Project 6 Design & Mitigation**:
  - Track depth/stencil twin resources cleanly in `src/`: create a `R32_TYPELESS`/`R24G8_TYPELESS` depth-stencil resource for OM DSV passes and synchronized color/typeless twins (`R32_UINT`/`R8_TYPELESS` or staging buffer copy) whenever compute/UAV/SRV stencil access is requested, keeping explicit transition state for both.

### 1.5 Console-Only Render Target / UAV / Depth-Stencil Formats
- **Reference Observation (`cool_fox/safe-run-error.log:2066-2068`, `victory-gpu/src/resource.rs:248-311`)**:
  NVIDIA PC drivers reject RTV/UAV creation for console-supported formats:
  - `DXGI_FORMAT_B5G5R5A1_UNORM` (`86`) -> PC RT fallback `R8G8B8A8_UNORM` (`28`)
  - `DXGI_FORMAT_B4G4R4A4_UNORM` (`115`) -> PC RT fallback `R8G8B8A8_UNORM` (`28`)
  - `DXGI_FORMAT_R9G9B9E5_SHAREDEXP` (`67`) -> PC RT/UAV fallback `R16G16B16A16_FLOAT` (`10`)
  - `DXGI_FORMAT 118..120` (16-bit depth+stencil formats) -> PC fallback `R24G8_TYPELESS`/`D24_UNORM_S8_UINT` (`44..47`)
- **Failure Mode**: Creating a D3D12 PSO or RTV with an unsupported format fails silently or drops the render pass cleanly (yielding black output).
- **Project 6 Design & Mitigation**:
  - Add queryable host format translation / compatibility normalization in `project6::rhi` and validate fallback RT round-trips with synthetic render-target tests on both WARP and NVIDIA hardware `--validate`.

### 1.6 Shader Lowering (Wave64 -> Wave32), Native Containers & Descriptor Slots
- **Reference Observation (`victory-azter/docs/bug-journal.md:19`, `victory-shader/src/native.rs`)**:
  - Scarlett executes AMD GFX10 Wave64 shaders natively; RTX 3050 runs Wave32. Incorrect Wave64->Wave32 lowering in compute shaders such as `CS_AlphTransmissionPrefilterMip` zeroed output UAVs, producing black screen tiles.
  - Xbox `DXBC` containers embed `XDAT` -> `XBCH` -> `FSSM` / `ACCC` -> `FSPX` / `PRIV` (`RTS0`) payloads and `SGD5` (`0x000D_DCE7`) deflate streams (verified directly at `0x086f8e0` / `0x51189f0` in `game_scarlett_master.exe`).
  - Dynamic descriptor slot exhaustion drops draw calls silently.
- **Project 6 Design & Mitigation**:
  - Extend `project6::inspection::shader_container` to extract root signatures (`RTS0`), validation metadata (`PSV0`), signatures (`ISG1`/`OSG1`), and Xbox container markers (`XDAT`/`xbop`/`FSPX`/`PRIV`) with strict bounds-checked synthetic unit tests.
  - Keep `project6::descriptors` strict against unreported heap writes and bounded descriptor lifetimes (`descriptor_table`, `descriptor_writes`, `d3d12_descriptor_dispatch`).

### 1.7 Subresource Pitch, Alignment & Odd Block Dimensions
- **Reference Observation (`docs/evidence/victory-reference.log`)**:
  Real game traces show non-power-of-two BC1 uploads (`66x66` `BC1_UNORM`, `268x212`, `328x276`, `134x106`, `1328x1096`).
- **PC D3D12 Contract**:
  - For `BC1_UNORM` (`4x4` texels, `8` B/block), a `66x66` texture rounds to `ceil(66/4) = 17` block columns (`17 * 8 = 136` linear bytes/row) and `17` block rows (`2,312` linear packed bytes).
  - `CopyTextureRegion` on D3D12 requires `RowPitch` aligned to `D3D12_TEXTURE_DATA_PITCH_ALIGNMENT` (`256` bytes -> `256 * 16 + 136` minimum upload footprint).
  - **Distinction Notice**: Project 6's `rhi_texture_replay_test` already validates CPU linear->D3D12 upload->GPU copy->readback round-trips for these exact shapes (`66x66` etc.); whether an external log field (`row_pitch=264`) represented `66 * 4` RGBA staging before BC1 conversion or caller-padded linear stride remains a *reference observation* distinct from Project 6's verified D3D12 `RowPitch=256` upload path.

---

## 2. Reproducible Synthetic Test Matrix (`CTest`)

Every fix above maps to a self-contained synthetic test (requiring no proprietary game files in Git) executed on both WARP and RTX hardware (`--validate`):
1. `p6_shader_container_test`: Synthetic DXBC + `RTS0`/`PSV0`/`ISG1`/`OSG1` + Xbox `XDAT`/`xbop` container metadata parsing.
2. `p6_xbox_texture_layout_test`: AMD `addrlib` FNV-1a vectors, mip-tail-first byte extents (`bytes_from`), tile/detile round-trips, BC block dimensions, odd pitches, dual-plane D/S offsets.
3. `rhi_texture_replay_test` + `rhi_correctness_test`: Mip-clamped SRV sampling (proving partial mip chains never sample uninitialized mip 0), console format fallback (`B5G5R5A1` / `R9G9B9E5` -> host RT fallback), depth/stencil view & alias copy safety, WARP + hardware `--validate`.
4. `p6_scarlett_abi_test`: Build-locked PE identity checks, guest CPU VA -> GPU VA linear translation (`[0x9E1DAC0..0x9E1DAD0]`), `grcBuffer`/`grcTexture` descriptor decoding, and guest-to-host resource mapping without dangling lifetimes.

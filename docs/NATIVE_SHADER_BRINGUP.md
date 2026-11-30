# First native pixel shader variant

The pinned title contains a 924-byte DXBC container at file offset `0x688f535`
and RVA `0x6890935`. Its declared four-byte LLVM range has no bitcode magic.
The `XDAT` index points to `XBCH` kind `0xD`. `FSSM` identifies a 192-byte
pixel-stage code range and a Wave64 declaration. `p6_shader_inventory` can
inspect this range without writing any original shader bytes to disk.

In the verified `32_R` export patch, the program reads flat `TEXCOORD0.x`
and exports that same scalar as `SV_Target0.x`. The reachable path performs
no cross-lane operations or arithmetic. Choose an `R32_FLOAT` target. The
default packed-FP16 export and other containers require their own evidence.
The current lowering authenticates the entire original container and requires
the caller to select the verified variant.

```powershell
$title = 'D:\path\to\game_scarlett_master.exe'
$dxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\dxc.exe'
New-Item -ItemType Directory -Force local\native-pixel-validation | Out-Null
.\build-strict\Release\p6_shader_inventory.exe $title 0x688f535 --lower-32-r |
  Set-Content -Encoding utf8NoBOM local\native-pixel-validation\pixel.hlsl
& $dxc -T ps_6_0 -E main -WX -Fo local\native-pixel-validation\pixel.dxil local\native-pixel-validation\pixel.hlsl
.\build-strict\Release\p6_d3d12_native_pixel_test.exe --emit-vs |
  Set-Content -Encoding utf8NoBOM local\native-pixel-validation\vertex.hlsl
& $dxc -T vs_6_0 -E main -WX -Fo local\native-pixel-validation\vertex.dxil local\native-pixel-validation\vertex.hlsl
.\build-strict\Release\p6_d3d12_native_pixel_test.exe `
  local\native-pixel-validation\pixel.dxil local\native-pixel-validation\vertex.dxil $title
```

The Windows SDK compiler accepted this output. Its DXIL reports flat
`TEXCOORD0.x` and a scalar `loadInput.f32` feeding `storeOutput.f32`.
The emitter also preserves the original unread `SV_Position` input so the
desktop pipeline links `TEXCOORD0` at the original register. D3D12 WARP used
the translated original `PRIV` root signature and authored geometry to draw
and read back three bit-exact `R32_FLOAT` values `-2.5`, `0.125`, and `1.75`.
The selected Float32 variant did not appear in the available reference logs.
Live PSO selection remains open for Float32.

## Trace-linked UInt32 export

The 932-byte original container at file offset 0x688d66f has runtime shader
key 3fcf2e878b000017. The historical VIctory draw records a 10 by 12 R32_UINT
target with a full viewport and scissor, depth and blend disabled, and three
vertices in one instance. Its original input signature places SV_Position
at row 0 and flat Float32 TEXCOORD0 at row 1. The selected 32_R path exports
that input's first dword unchanged to SV_Target0. SDK DXC lowers asuint to
a bitcast, which preserves the stored word for the R32_UINT target.

Run p6_shader_inventory at 0x688d66f with --lower-32-uint and pass --uint32
to both p6_d3d12_native_pixel_test invocations in the procedure above. The
fixture verifies the translated original PRIV root signature, writes triangle
vertices with different values, and uses D3D12 WARP readback to check flat
interpolation and bit-exact output. Readback matched 0xbf800000, 0x40200000,
and 0x3f800123. A numeric conversion produced zero at the first sample and
failed the fixture. This draw uses authored vertex inputs and independent
commands.

## Paired original vertex and pixel stages

The 992-byte vertex container at file offset `0x688cd3c` matches historical
shader key `dfafaf385b2f94e8`. `ISG1` declares unsigned `SV_VertexID` and the
vertex outputs are `SV_Position` at row 0 and Float32 `TEXCOORD0` at row 1.
The original GPU code reads two words at byte offsets `0` and `12` from a
raw buffer. `PSV0` and both compact `PRIV` records agree on an SRV in root
slot 0 at `t0, space3`. The VS and PS root signatures differ in the input
assembler flag. The historical trace records the root slot and does not
identify the serialized signature variant.

For each header, its low nibble must match the expected number of components
(`3` for clip position and `4` for the varying). The address for a matching
header is `((header >> 7) & 0x01fffffc) + vertexID * ((header >> 3) & 60)`.
The shader reads three position words or four varying words as Float32 bits.
It uses zero words for a mismatched component count, and writes position `w`
as `1.0`. The path performs no cross-lane operations. As desktop root SRVs
carry no bounds, validate the original addressing against the immutable
backing and the complete nonindexed draw range before submission.
[Microsoft D3D12 root signatures](https://learn.microsoft.com/en-us/windows/win32/direct3d12/root-signatures-overview)

After compiling the UInt32 pixel shader above, emit and compile the paired
vertex shader from the exact original container:

```powershell
.\build-strict\Release\p6_shader_inventory.exe $title 0x688cd3c --lower-vertex |
  Set-Content -Encoding utf8NoBOM local\native-pixel-validation\paired-vertex.hlsl
& $dxc -T vs_6_0 -E main -WX -Fo local\native-pixel-validation\paired-vertex.dxil local\native-pixel-validation\paired-vertex.hlsl
.\build-strict\Release\p6_d3d12_native_pixel_test.exe `
  local\native-pixel-validation\uint-pixel.dxil local\native-pixel-validation\paired-vertex.dxil $title --uint32 --paired
```

WARP ran both lowered original stages with the translated VS `PRIV` and the
recorded 10 by 12 render target, viewport, scissor and triangle count. All
120 pixels were bit-exact in both draws. The populated header produced
`0x3f800123`, and the mismatched varying count produced zero over a nonzero
clear. Start vertex and source buffer contents are authored. The trace
contains neither. The run exercised the reconstructed shaders outside the
title process.

## Trace-linked A8 pass

Historical VIctory `run-f0519502` frame 9000 and `run-102891af` frame 5400
record a three-vertex, one-instance draw to a 3840×2160 `A8_UNORM` target
using VS key `dfafaf385b2f94e8` and PS key `06295fb1d1aefb78`. The 964-byte
pixel container at file offset `0x688e86f` matches the latter BLAKE3 key.
Its `FSSM` path reads the four flat `TEXCOORD0` components. The explicit
`32_ABGR` export patch replaces the packed path with a four-component export.
The reachable instructions are lane-local. The reference draw records the
target and shader keys. The original export preset and source pixels still
need capture.

Emit the pinned pixel stage with `p6_shader_inventory $title 0x688e86f
--lower-32-abgr-a8`, compile it through SDK DXC as `ps_6_0`, then run
`p6_d3d12_native_pixel_test <alpha.dxil> <paired-vertex.dxil> $title --alpha8
--paired`. The fixture queries support for a native `A8_UNORM` render target
and uses the translated original vertex-stage `PRIV`. Both WARP and the RTX
3050 Laptop GPU (`10de:25a2`) verified all 8,294,400 bytes in each draw.
Authored alpha 0.25 with red 1.0 produced `0x40`. A bad varying header produced
zero against a nonzero clear. A red-channel control produced `0xff` and
failed the test. The RTX run held the shared test lease and reported zero
D3D12 GPU-based validation errors.

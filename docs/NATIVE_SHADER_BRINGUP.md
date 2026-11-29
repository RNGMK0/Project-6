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
commands. The original paired vertex shader is the next validation target.

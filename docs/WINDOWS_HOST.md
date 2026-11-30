# Windows compatibility host

`p6_windows_host --preflight <image.exe>` uses the existing exact-image probe
and PE import parser. The report lists the missing providers, regular or delay
imports, static call-site evidence, and the corresponding Windows capability.
File presence is checked beside the executable and in Windows System32 and
SysWOW64. Export compatibility, DLL load order, and provider initialization
require additional evidence. Exit 3 means the pinned image was recognized and
launch remains blocked. Exit 1 means the preflight could not verify the image.

The pinned title SHA-256 is
`E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993`.
The probe matched 22 function prefixes and nine renderer storage locations
in a non-executing mapping. The seven absent DLLs are regular static imports.
[Static dependency and call-site notes](RAGE_NON_RHI_DEPENDENCIES.md)

| Provider | Windows capability | Remaining contract |
| --- | --- | --- |
| `d3d12_xs.dll` | [Desktop D3D12 device creation](https://learn.microsoft.com/en-us/windows/win32/api/d3d12/nf-d3d12-d3d12createdevice) | Xbox device and queue ABI |
| `xg_xs.dll` | [D3D12 texture footprints](https://learn.microsoft.com/en-us/windows/win32/direct3d12/upload-and-readback-of-texture-data) and Project 6 tiling conversion | Console swizzle and ABI |
| `xmem.dll` | [VirtualAlloc](https://learn.microsoft.com/en-us/windows/win32/api/memoryapi/nf-memoryapi-virtualalloc) and D3D12 placed resources | Console address and memory contracts |
| `AcpHal.dll`, `xapu.dll`, `chad.dll` | [XAudio2](https://learn.microsoft.com/en-us/windows/win32/xaudio2/xaudio2-introduction) | Console DSP, address mapping and command queues |
| `XCRDAPI.dll` | [DirectStorage factory and staging buffer](https://learn.microsoft.com/en-us/windows/win32/dstorage/dstorage/nn-dstorage-idstoragefactory) | Guest import binding, queue and file ABI |

The first adapter opens the Windows SDK v0 GameInput factory by name from
System32, retains the interface while polling, and releases it before
unloading the module. `p6_windows_host --input-check` runs the Windows factory
and gamepad query. The owned fixture covers argument rejection, missing
provider and missing export, plus acquiring, releasing, and reopening the
real provider. The RTX machine returned the documented no-reading result.
The original ordinal and Xbox interface version remain unverified.
[GameInput factory](https://learn.microsoft.com/en-us/gaming/gdk/docs/reference/input/gameinput/functions/gameinputcreate)

The app-state adapter registers and unregisters the official Windows
suspend/resume callback. The host fixture passed null-callback rejection,
registration, cleanup and reopen. A callback during suspension and the
Xbox constrained-state contract still need evidence.
[Windows app-state registration](https://learn.microsoft.com/en-us/windows/win32/api/appnotify/nf-appnotify-registerappstatechangenotification)

## Observed stock launch

On the verified image, the shared GPU lock ran a foreground PowerShell
helper that used `System.Diagnostics.Process.Start` with shell execution
disabled and the executable's directory as its working directory. The
helper inherited the normal Windows environment and waited on the returned
process handle. The helper and its child used `SEM_FAILCRITICALERRORS` to
return loader errors without modal dialogs. Windows returned PID 22396.
The child exited after 447 ms with `0xC0000135` (`STATUS_DLL_NOT_FOUND`).
The DLL name and load order were unavailable in this result. There was no
evidence of entitlement code or renderer initialization. A previous direct
PowerShell invocation returned only the wrapper's zero and supplied no child
exit evidence. The blocking result above comes from the child process handle.
The console host uses preflight for title checks and leaves launch to the
explicit stock-load diagnostic.
[Windows process initialization](https://learn.microsoft.com/en-gb/windows/win32/api/processthreadsapi/nf-processthreadsapi-createprocessa) ·
[NTSTATUS codes](https://learn.microsoft.com/en-us/openspecs/windows_protocols/ms-erref/596a1078-e883-4972-9bbc-49e60bebca55)

The same launch method from the title directory reproduced
`0xC0000135` on PID 3576 after 16 ms. The shared lease covered the lifetimes
of the helper and child. Windows Performance Recorder could not start the
FileIO profile in this session and returned `0x80070005` (access denied).
An authorized loader trace with file-I/O tracing access is the next way to
identify the first unresolved module. The current Windows adapters do not
resolve any of the seven missing static providers.
[Windows Performance Recorder](https://learn.microsoft.com/en-us/windows-hardware/test/wpt/wpr-command-line-options)

The WARP fixture matched the exact mapped image and verified the cooperative
buffer route with authored inputs. Historical VIctory logs provide diagnostic
draw and presentation evidence. They contain no live run through this host.

## Import census

`p6_pe_import_inventory <image.exe> --census` outputs one TSV row per
import. Regular and delay imports share the same export matching rules.
For ordinary DLLs, the tool reads PE export tables from the executable's
directory or the architecture-appropriate Windows system directory.
Windows API-set contracts resolve through the system loader on x64.
The census never starts the title or loads app-local DLL code.

* **Verified** means a resolvable import with an independently tested Windows
  adapter contract. It does not show a title call executed successfully.
* **Export found but compatibility unverified** means a candidate exports the
  requested case-sensitive name or ordinal. A forwarding entry is evidence
  of the export, and still needs compatibility verification.
* **Missing** means the inspected candidates supplied no matching export.

The pinned title produced 587 rows. There were 2 verified app-state imports,
548 unverified matches, and 37 missing entries across the seven providers
above. The loader exit code and this census answer different questions. The
census has no startup ordering information. Tests build import and export
tables from owned bytes and run the CLI against the owned input fixture.
[VIctory Census reference](https://github.com/cyberclanker/victory-rhi/blob/gtx970/apps/victory/src/main.rs#L65-L88) ·
[PE import and export directories](https://learn.microsoft.com/en-us/windows/win32/debug/pe-format)

## DirectStorage factory check

The host adapter recognizes the pinned title's factory IID, wraps the
documented Windows factory, and forwards the staging size and result.
The owned CTest exercises exact IID selection, argument rejection, output
clearing, HRESULT propagation and cleanup. The test suite works without the
DirectStorage SDK. The live Windows factory check uses the optional Microsoft
SDK headers and redistributable from the same package.
[Exact title call and XCL comparison](XCL_PROVIDER_COMPARISON.md#storage-contract)

Extract Microsoft's DirectStorage package outside the repository and set
`$sdk` to its top-level directory. Keep both redistributable DLLs alongside
the built host executable as required by the default DirectStorage core
search. `--storage-check` requires the absolute DLL path.

```powershell
$build = 'D:\Project 6\build-windows-xcl-provider'
cmake -S . -B $build -A x64 '-DCMAKE_CXX_FLAGS=/W4 /WX /EHsc /GR' "-DPROJECT6_DSTORAGE_INCLUDE_DIR=$sdk\native\include"
cmake --build $build --config Release --parallel
ctest --test-dir $build -C Release --output-on-failure
Copy-Item "$sdk\native\bin\x64\dstorage.dll", "$sdk\native\bin\x64\dstoragecore.dll" "$build\Release"
& "$build\Release\p6_windows_host.exe" --storage-check "$build\Release\dstorage.dll"
```

On this machine the standalone check with the 1.2.3 package returned
`E_NOTIMPL` when the core DLL lived only by the externally loaded DLL.
With both package binaries beside the host executable, the factory accepted
32 MiB in two separate runs. A missing DLL returned `0x8007007E`. These
checks ran the Windows provider directly. No title process participated.
[Microsoft DirectStorage package 1.2.3](https://www.nuget.org/packages/Microsoft.Direct3D.DirectStorage/1.2.3) ·
[Microsoft DirectStorage deployment guidance](https://github.com/microsoft/DirectStorage/blob/main/Docs/DeveloperGuidance.md)

## Reproduce the build and preflight

```powershell
cmake -S . -B build-host -A x64 '-DCMAKE_CXX_FLAGS=/W4 /WX /EHsc /GR'
cmake --build build-host --config Release --parallel
ctest --test-dir build-host -C Release --output-on-failure
.\build-host\Release\p6_pe_import_inventory.exe $title
.\build-host\Release\p6_pe_import_inventory.exe $title --census
.\build-host\Release\p6_rage_probe.exe --map-image $title
.\build-host\Release\p6_windows_host.exe --preflight $title
.\build-host\Release\p6_windows_host.exe --input-check
.\build-host\Release\p6_windows_host.exe --app-state-check
.\build-host\Release\p6_rage_observation_test.exe $title
```

Set `$title` to the local pinned executable. The title and raw local results
stay outside the repository. The first strict MSVC 19.44.35229 run passed
22/22 CTests. The census and app-state checkpoint adds two CTest cases.

# RAGE renderer lifecycle

Verified against the non-executing Scarlett image with PE timestamp `0x6af783d4`
and SHA-256 `E95020B2FA4A721DB3DF59FDECF75621730AC559D8835252F6C3B658D5A08993`.
Addresses below are RVAs. Function ranges come from the x64 exception table.
The evidence is static disassembly of the original image. Live callback delivery
and thread ordering still need an authorized host capture.

## Initial startup

| Call RVA and bytes | Target and unwind range | Return RVA and use |
| --- | --- | --- |
| `0x2240706` `E8 F5 41 16 02` | Engine startup wrapper `[0x43a4900, 0x43a495b)` | `0x224070b`, immediately makes another call |
| `0x43a490c` `E8 4F FA 45 01` | Renderer startup wrapper `[0x5804360, 0x580445b)` | `0x43a4911`, immediately makes another call |
| `0x5804379` `E8 72 0A 1F FC` | Renderer subsystem startup `[0x19f4df0, 0x19f5297)` | `0x580437e`, calls `0x58045b0` without reading the result |
| `0x19f4f4f` `E8 EC 34 A8 00` | Device and queue startup `[0x2478440, 0x2479682)` | `0x19f4f54`, `84 C0 75 01 CC` tests AL and traps on zero |
| `0x19f5198` `E8 F3 44 A8 00` | Post-device setup `[0x2479690, 0x2479752)` | `0x19f519d`, reads an independent global |

The renderer startup wrapper forwards the borrowed config pointer in RCX. The
subsystem copies `0x1e8` bytes from it into title storage at `0xa9437b8`. The
subsystem subsequently initializes the device, builds further renderer state and
runs post-device setup before returning. Its epilogue leaves RAX as set by earlier
work. Ignore AL and EAX at `0x580437e`.

The device initializer has no caller-supplied device or queue arguments. Its
ordinary return is `EAX=0` or `EAX=1` via `mov eax,esi` at `0x24787bb`. The final
success path sets SIL to one at `0x247967a` after ESI was cleared at `0x2479634`.
The caller reads AL. This is the point to pair the Boolean with global presence.

The runtime exposes `p6_rage_observe_renderer_lifecycle_v1` at the checked
device return `0x19f4f54`, subsystem continuation `0x580437e`, and outer
shutdown entry `0x22468c0`. The probe also verifies the shutdown tail chain.
The callback reads device and direct queue slot presence from the same
registered image. It interprets `EAX` only for the device return, where 0 and
1 are the verified values. The exact image mapped without execution reports
empty slots, including when the fixture supplies an authored success result.
Live ordering, nonzero slot identities and backend activation still need host
evidence.

- The call at `0x24785b7` to `D3D12XboxCreateDevice` receives `&[0x75df048]` in
  R9. On success, `0x24785d4..0x2478628` copies this pointer to eleven other
  slots, including `0x8759d00`. These stores copy the same identity.
- The device vtable call at `0x247878a` (slot `+0x40`) creates the primary direct
  queue, with `&[0x8759ff8]` in R9 and a descriptor whose first DWORD is zero.
  `0x24787e2` then calls a queue-state initializer that stores the queue pointer
  in its own record after allocating its state.
- Both globals can become nonzero before full initialization. A failed primary
  queue creation releases the device through `0x8759d00` at `0x24787a4` and
  returns zero without clearing the device aliases. Later setup also has early
  failure returns after the queue has been created. Use the returned AL to
  classify the device initializer, even when both slots are occupied.

## Shutdown and reset

The verified outer shutdown call is `0x22468c0` (`E8 BB E0 15 02`) in
`[0x2246820, 0x2246921)`. It calls `[0x43a4980, 0x43a4993)`. The same return
address `0x22468c5` is carried through three tail transfers.

| Tail jump and bytes | Target |
| --- | --- |
| `0x43a498e` `E9 2D 36 0F FE` | `0x2497fc0` leaf thunk |
| `0x2497fc0` `E9 CB FA FF FF` | Engine teardown `[0x2497a90, 0x2497b12)` |
| `0x2497b0d` `E9 5E 3A FF FF` | Renderer teardown `[0x248b570, 0x248be46)` |

Renderer teardown uses the original main queue in `PresentX` at `0x248b68a`
and releases the queue at `0x248bcc4` through vtable slot `+0x10`. After clearing
other renderer state, it loads the device from `0x8759d00` and tail-jumps to its
release at `0x248be42`, also through slot `+0x10`. The outer caller ignores the
result and reloads its own engine object from `0x9ab39d8` at `0x22468c5`.
The teardown leaves the device pointer and queue pointer slots populated. Those
values can therefore be stale after shutdown. The release sites show that the
title owns the references used here. Total reference counts and GPU completion
require separate evidence.

Display-resource reset is a separate virtual path. The first entry at
`0x61ecd10` points to `[0x2473560, 0x247364c)`, which takes the display/controller
object in RCX. On the guarded reset path it reads the byte at `0x801335c`.
When the byte equals one, target teardown runs at `0x24735b1`
(`E8 DA 00 00 00` to `0x2473690`). A nonzero byte enables resource rebuild at
`0x2473601` (`E8 4A 02 00 00` to `0x2473850`). Teardown includes the buffer
release call at `0x24736e8`, and rebuild creates views through `0x501f530`.
The reset operates on the existing renderer. The verified entry is in the
virtual table, and a trusted indirect caller remains to be identified. The
pooled command-list reset chain `0x18851e -> 0x2474be0 -> 0x2474cc0` also leaves
the renderer generation intact.

## Cooperative capture contract

1. Authenticate the exact loaded call path. Pair a host-provided original
   return address with a session and invocation token on the calling thread.
   At `0x19f4f54`, report the captured AL and the presence of each original
   global. Successful device startup requires AL equal to one and both fields
   present. Treat missing fields or inconsistent sequences as incomplete.
2. When readiness requires subsequent engine setup, require the same thread's
   enclosing invocation to return at `0x580437e` with a successful device
   observation. Use call completion alone for this outer return.
3. Invalidate the active renderer generation at the authenticated outer shutdown
   call `0x22468c0` before continuing original teardown. The paired return
   `0x22468c5` confirms completion without reading AL or requiring zero globals.
   Keep display reset separate from this generation transition.

The host supplies its own Project 6 `Device` through the existing adapter
interface. The capture needs phase, call and return RVAs, a session-scoped
invocation identity, the device initializer's AL, and two presence bits. Read
the approved slots synchronously as opaque values and track the renderer
generation explicitly.

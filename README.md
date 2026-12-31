<!-- SPDX-License-Identifier: BSD-2-Clause -->
<!-- Copyright (c) 2026 The Blueberry Pie OS Authors -->

# PIEGfx

PIEGfx.kext supplies administrator display and GPU access on PIE.
It supports BCM2711, BCM2712, RK3566 and H700.
On the SM8250 it supports the Adreno 650. The daemon copies pictures to the console.
On the MT8189 it supports the Mali-G57 and overlay unit 0.
The bundle version and public ABI version are 1.
Native display programming and GPU scheduling belong to pie-gpud.
Input belongs to pieinput.

## Build

Use pietoolchain-host 0.3.3 or later and pietoolchain-sdk 0.3.6 or later.
The development root needs kernel development files and pieosurface-dev 1 or later.
The workflow uses workflows v18.

```
make KERNEL_DEV=KERNEL_DEV_ROOT PIE_SDK=PIE_SDK_ROOT O=build
make KERNEL_DEV=KERNEL_DEV_ROOT PIE_SDK=PIE_SDK_ROOT O=build DESTDIR=STAGING_ROOT install
```

`PIETOOLCHAIN` defaults to `/usr/lib/pietoolchain`.
`KERNEL_DEV` defaults to `/var/lib/pietoolchain/cross-root`.
The build combines the SDK and development root under `O/sdk`.
`kext.mk` checks the BCM2711, BCM2712, RK3566, H700, SM8250 and MT8189 symbol sets.
Both the kext and piegfxctl build with warnings treated as errors.

`piegfx` installs the kext and piegfxctl.
`piegfx-dev` installs PIEGfx.h, PIEBootFramebuffer.h, PIEVOP2.h and PIEGfxHVS.h.
VOP2 recovery images and helpers stay private.
The runtime requires pieosurface 1 or later.

Build and runtime kernel dependencies require 12377.121.6+pie33 or later.
The runtime also requires pie-console-copy-abi exactly 2.
`python3 debian/update-copyright.py` regenerates the local build-input list.
The package proof verifies that list against the build trace.

## Clients and discovery

| Client | Open type | Ownership |
| --- | --- | --- |
| Metadata | `kPIEGfxMetadataClient` | Queries. Multiple connections. |
| Display | `kPIEGfxDisplayClient` | One connection. Claims the console at open. |
| GPU | `kPIEGfxGPUClient` | One connection. Leaves the console alone. |
| Media | `kPIEGfxMediaClient` | One connection to the RK3566 video decoder. |
| Copy | `kPIEGfxCopyClient` on PIEBootFramebufferController | One synchronous console-copy connection. |

Display and GPU connections have separate queues, handles and register mappings.
Closing either connection preserves the other connection.
Metadata queries acquire neither hardware role nor console ownership.
The method table carries an explicit role mask for every selector.

`GetInfo` returns a targets array.
Each entry names V3D, Mali, HVS or VOP2 and gives its role, DMA mask and coherency.
Per-target flags report current resource readiness and verified DMA reach.
Console recovery availability is a runtime condition.
GPU availability survives failed VOP2 initialization.
Mali activation uses the qualified board profile from the device table.
RK3566 boards include the RG353V and the Miyoo Flip.
The RG40XX H uses the H700 Mali target with 32-bit DMA addresses.
That target is noncoherent. Its native Display backend is the DE33 target, described below.
Retirement checks only Mali for H700 GPU storage.
On kernels with 4 KiB pages, scattered buffers are made of contiguous 16 KiB-aligned pieces.
Each 16 KiB client page is then one bus-contiguous run.
The pieces are one descriptor of separate allocations.
Pieces are 256 KiB, 128 KiB, 64 KiB, 32 KiB or 16 KiB.
When the kernel has no contiguous memory for one size, PIEGfx continues with half of it.
Later allocations for the same target start at the size that worked.
The initial wait before trying the next larger size is one second.
Only a refused try at a larger size doubles the wait, up to 128 seconds.
A refusal at 16 KiB alone leaves the retry time unchanged.
Reaching 256 KiB again halves the wait.
Clients map each piece through its own buffer descriptor.
Mali startup requires a nonzero fixed range from the managed clock interface.
If the range query returns Busy, the next Mali query or power request retries preparation.
Power and clock checks use that qualified rate.
An invalid range leaves the GPU unavailable and returns a preparation error.
The qualified fixed rates are 200 MHz on the RG353V, 198 MHz on the Miyoo Flip and 432 MHz on H700.
The MT8189 uses a noncoherent 36-bit Mali target.
Its clock range gives the highest rate the supply allows, up to 772 MHz.
The kernel can slow a hot GPU or defer another raise for five seconds.
A successful request can leave the GPU at its present rate. ClockGet reports that rate.
H700 needs a kernel implementing managed GPU power in place of the stubs.
Copy uses the console binding's width, height and row bytes on portrait panels.
An absent VO domain is optional for Copy and acquires no power reference.
SoC detection uses compatible strings independently of that profile.

Resource queries take role-local enumeration ordinals.
Use the returned `index` for subsequent register, mapping and interrupt calls.
Indices may contain gaps.
The metadata connection sees the complete inventory.
Hardware connections see only their role's resources and targets.

| Group | Selectors | Calls |
| --- | --- | --- |
| Discovery | 0–3 | GetInfo, GetRegion, GetInterrupt, GetBootMode |
| Registers | 4–6 | ReadRegisters, WriteRegisters, MaskedWriteRegisters |
| Interrupts | 7–9 | EnableInterrupt, DisableInterrupt, AckInterrupt |
| Memory | 10–16 | AllocateBuffer, FreeBuffer, ImportSurface, ReleaseSurface, GetSegments, SyncBuffer, ReleaseMemoryBatch |
| Power | 17–21, 28 | GPUPower, GPUPowerState, ClockGet, ClockSet, ClockRange, ClockSetState |
| Console | 22–26 | SetConsoleMode, SetGraphics, ConsoleShown, ConsoleHidden, NotifyDisplayDone |
| Mali release | 33 | ReleaseMaliMemoryBatch |
| GPU suspend | 34 | GPUSuspendAck |
| Memory limit | 35 | MemoryLimit |
| MT8189 display | 41–42 | OVLSubmit, OVLGetState |
| Adreno | 43–46 | AdrenoZap, AdrenoTable, AdrenoFlush, AdrenoGetState |

See [PIEGfx.h](include/PIEGfx.h) for fixed-width structures and usage constraints.
Memory type 0 maps the event queue.
`RegionBase + region.index` maps a register window.
`BufferBase + handle` maps an allocated buffer.
Mappings are revoked at connection close and death.
Notification registration and queue detachment share the interrupt gate.
Interrupt Enable, Disable and Ack use separate admission from slow client methods.
They check line ownership under the interrupt gate.
Close detaches the lines and drains admitted interrupt calls before cleanup.
Close masks each line but keeps its interrupt source registered until the service stops.
Two lines can share one interrupt vector, as the BCM2711 pixel valves 1 and 4 do.
Removing the last source of a shared vector unmasks the vector with no handler.
A device that still asserts the line would then interrupt without end.
An interrupt call that finds a Mali fault claims mapping revocation when no method is active.
Otherwise the active method or final register caller drains it.
Exclusive completion rechecks pending faults before admitting another method.
Register calls that wait longer than one millisecond log their selector and last observed blocker.
ReleaseDisplay and service stop reject new notification ports before releasing the queue.

Clear an interrupt's hardware cause before acknowledging its queued event.
The line remains masked until acknowledgement.
A full queue retains undelivered events and keeps their lines masked.

## Video decoder

The Media connection drives the VDPU121 of the RK3566. See [PIEGfxMedia.h](include/PIEGfxMedia.h).
It has its own lock, queue, handles and interrupt thread. A dead decoder leaves Display and GPU running.
The kernel owns its MMU. Every address space has its own page tables.
Registers are read and written by call. The MMU's registers are never writable.
Power goes through the kernel's domain manager. A power cycle stops a decoder in any state.
The manager proves the bus idle before it takes the power. Until then the clocks and page tables stay on.
Another client of the power domain makes that proof impossible.
A failed proof ends all use of the decoder until a restart. Its memory stays pinned. The system still sleeps.
An interrupt counts only when the decoder's register tells it and a picture runs.
What an earlier picture left is cleared before the next one starts. The decoder's own timeout needs a stop.
Open returns Unsupported on kernels that do not manage the video domain.
`piegfxctl media info`, `media read` and `media space` bring the decoder up step by step.

## Storage and retirement

AllocateBuffer requires either WriteCombined or Cached explicitly.
Contiguous is an optional additional flag.
MemoryInfo returns the effective cache policy.
Imports report their surface's actual cache policy.
SyncBuffer validates the entire requested range before cache maintenance.
Clean publishes CPU writes. Invalidate follows completed device writes.
Cache maintenance may clean and invalidate together.
Do not dirty storage while a device owns it.
WC storage needs only the ordering barrier.

FreeBuffer releases an allocation. ReleaseSurface releases an import.
ReleaseMemoryBatch validates up to 64 distinct live handles before hardware access.
It reports a result for each entry and releases only successful entries.
Busy leaves the handle, backing and use count intact.
Each Busy entry carries a cause, and the kernel logs a handle's cause when it changes.
Console allocations remain retained and cannot be released individually.

Each connection may hold 256 MiB in buffers and imports together.
MemoryLimit reads or changes that limit on a GPU connection.
The largest limit is half of the RAM, at most 4 GiB and at least 256 MiB.
A new limit applies to the next allocation or import. It needs no restart.
A limit below the memory in use frees nothing. New storage is refused until enough is released.
One buffer or import stays at most 256 MiB.
pie-gpud sets the limit from `pie-gpuctl gpu memory`.

ReleaseMaliMemoryBatch needs the MaliAddressSpaces extension on a GPU connection.
Each entry names the Mali address spaces that could still reach the handle.
The kernel locks and flushes each named, programmed space with FLUSH_MEM.
Other address spaces keep running, and so does the named space's session.
Storage that holds a programmed root table stays Busy.
A named space with a pending MMU fault or an unfinished flush keeps the handle Busy.
A lock or flush that times out is undone with UNLOCK once the address space reads idle again.
The command is never written while the space is active.
If the space stays active, or UNLOCK times out, the kernel revokes the Mali register mappings.
This happens for every stuck space, also after an earlier Mali fault.
The other release calls prove the whole Mali idle: off and retired, or no space programmed and no job.

## MT8189 system suspend

On the MT8189, PIEGfx holds a driver assertion against idle and requested sleep
from start to stop, even when Copy drives the panel. The kernel can still sleep
on low battery or a thermal warning. The display has no resume support.
GPUSuspend is only available on the RK3566.

## RK3566 system suspend

The kernel asks each holder of the GPU domain before a system suspend.
PIEGfx answers for its Mali reference and keeps the reference and the vote.
A GPU connection that negotiated the GPUSuspend extension gets a suspend event on its queue.
The event index is kPIEGfxEventGPUSuspend and its count is a new sequence.
The client stops new jobs, finishes or fails back every job, masks the Mali interrupts,
disables its lines and unmaps the Mali registers.
Then it calls GPUSuspendAck with the sequence and 0, or 1 to refuse.
PIEGfx waits 1.5 s for the answer.
After a 0 it takes method ownership, revokes the Mali mappings and disables the Mali lines.
PIEGfx checks that the held GPU domain is On before touching the Mali registers.
A fault or a missing On state stops the Mali and refuses suspend.
PIEGfx writes the three Mali interrupt masks to 0 and checks the job slots and address spaces for activity.
It answers the kernel within 1.9 s. Any failure or timeout refuses the suspend.
A GPU connection without the extension refuses it too.
With no GPU connection PIEGfx checks the Mali alone.
From the suspend event to the resume, GPUPower On and Reset answer Busy.
When clock validation returns Busy, PIEGfx reads the GPU domain once.
A healthy On domain keeps the clock valid even if the kernel has already ended the suspend step.
After the quiesce the Mali power state reads Unknown and GPUPower answers Busy, Off included.
Mali mappings, register calls and EnableInterrupt return NotReady.
AckInterrupt clears the pending event and enables nothing.
A Mali AckInterrupt on a disabled line, or during a GPUPower operation, does the same.
So an event posted late is acked, and the line is enabled again afterwards.
A GPUSuspendAck after the wait ended, or for an old sequence, returns Aborted.
Storage the Mali used stays Busy, since no Mali register is read until the resume.
The resume event follows every suspend event and carries the same sequence.
Flag kPIEGfxResumeReset means the GPU was power-cycled.
Flag kPIEGfxResumeLost means the GPU faulted or its state is unknown.
A lost resume is permanent. PIEGfx keeps the lines off and revokes the mappings
as soon as active calls finish.
Otherwise it enables the lines it disabled.
A line with an event still pending stays masked until the client acks it.
After a successful resume the client resets the GPU before it takes jobs again.

The display controller loses its registers in a system suspend.
The kernel sets video port 1's mode again after the wake, but not the windows.
A Display connection that negotiated the DisplayResume extension gets an event after each wake.
Its index is kPIEGfxEventDisplayResume and its count is a new sequence.
Once video port 1 has left standby the client commits every window again,
enables its frame start interrupt again and finishes any commit that was in flight.
PIEGfx registers an IOPlatformWakeAction for this. The action only arms a timer.

Each object records its declared engine.
Import a shared IOSurface separately for every target that will reference it.
Shared imports keep the union of those engine references.
Single release, batch release, connection cleanup and service cleanup use one retirement path.
Every relevant engine must pass its retirement checks.
An absent V3D cannot establish Mali retirement.

VOP2 checks every Smart and Esmart region across all three video ports.
An enabled cluster window keeps all display storage Busy. PIE does not use the clusters.
Auxiliary controls must match a stable snapshot taken after boot handoff validation.
Nonzero boot defaults are accepted. A later change blocks retirement.
With NoIOMMU, stopped ports and disabled windows establish DMA idle.
Both display MMUs must still have paging, fault and stall bits clear.
An inactive MMU can read zero. Idle and replay bits remain required without NoIOMMU.
Retirement setup preserves new client-enabled frame starts for normal event delivery.
During a private wait, register RPCs update the retained client IRQ masks.
Reads show those masks and writes preserve private frame-start observation.
A wait ends by restoring only the INTR_EN bits the kernel changed.
Bits written directly during the wait keep their hardware value.
After a retirement wait the console port keeps frame start enabled while the client's line is enabled.
A direct enable during the wait looks like the kernel's own.
Other ports, and every port with the line disabled, get their saved enables back.
A lost frame start would stall the display owner. An extra one only costs an interrupt.
An RPC frame clear observes the private frame before acknowledging it.
Client Enable, Disable and Ack keep the observation source armed until the wait ends.
Repeated non-frame causes already pending do not add interrupt counts.
Each batch observes frame-start interrupts together and rechecks both display MMUs.
Unsupported compressed, LUT or writeback state refuses release.
With every output stopped, release checks that all DMA sources are disabled and configuration has latched.
Paging, faults and stalls block release in both display MMUs.
Without NoIOMMU, both must also report idle and an empty replay buffer.
The stopped state is checked before and after the shared register observation.
HVS checks active and pending lists and a shared frame-retirement interval.
It reads RGB565, 8888, 2101010, NV12, NV16, YUV420 and P010 planes, each with one to three pointers.
A list with any other plane keeps all display storage. The target flag PlaneFormats tells clients about these formats.
A powered V3D with its MMU disabled can reach any physical address.
Before such storage is released, the kernel stops the GMP and waits up to about 10 ms for it to drain.
Drained means the GMP reads back stopped, with no reads or writes counted or active and no busy configuration.
A GMP that is not stopped shows reads and writes active even when idle, so it is never checked unstopped.
The kernel then restores the GMP configuration it found. A batch stops the GMP once.
This is a best-effort check. The client is trusted not to start a job between the check and the release.
The BCM2711 TXP writeback is not offered. Its DMA writes are outside the HVS check.
Console snapshots hold up to 512 words per channel, including inactive GEN6 records.
Live list checks allocate storage above 256 words.
Failed list captures log the channel, head, count, first control and failing control.
The public header lists supported live layouts and the conditions that block unrelated releases.

Failed retirement quarantines backing.
Quarantine also retains the controller and survives repeated cleanup and service stop.
Quarantined objects are checked again after console restoration, client open and close and display commits.
On H700 a DE33 plan triggers the check 35 ms later. The plane it replaced retires at the vblank that applies the plan, at most two frames after the write.
A plan that replaces a plane holding quarantined storage always arms that check, even after the timer has backed off.
A timer also checks them, from 100 ms up to every 5 s, while any remain.
A VOP2 frame start with a pending configuration restarts the two-frame proof.
A timer check ends after two such frame starts in a row, so a committing display owner blocks methods for about two frames.
Release calls wait up to 250 ms.
Each object is freed once its engines are proved idle.
The PIEGfxRetainedMemory property holds the quarantined Count and Bytes.
GPU register RPCs serialize with lifetime operations.
ConsoleShown may admit Display register RPCs during verification.
It wakes admission waiters and drains overlapping calls before completing.
Buffer release and console storage changes keep register exclusion through the final check and commit.
Power, reset, mapping changes, fault drains and release keep register exclusion.
The daemon must serialize its direct MMIO with release, synchronization and power operations.
It must also serialize direct MMIO with ConsoleShown verification and restoration.

## Power and console recovery

GPUPower takes a target device and On, Off or Reset.
GPUPowerState takes a device and returns Off, On or Unknown on success.
If the Mali domain is On and the clock check fails, GPUPowerState returns NotReady.
Mali reports On only while its registers are accessible, and Off only once PIEGfx has retired it.
The client can retry a power request after Busy from suspend or the supply vote if the domain stays healthy.
A repeated PowerOn keeps live mappings when the domain is still On after Busy.
A first acquisition refused with an inherited kernel reference becomes a preparation error.
PIEGfx releases a newly acquired domain if clock setup fails and the domain remains healthy.
If rollback faults the domain after Busy, GPUPower returns NotReady.
A domain fault, a failed quiesce or a permanent power error on a running Mali
masks the Mali interrupts and retains its storage.
After a failed retirement the target loses Available and RetirementReady.
Clock operations use Core, GPU, M2MC, PixelBVB and Display IDs.
The Pi path translates those IDs to firmware clocks.
ClockSetState enables a Display-role Pi clock and returns effective On.
It sends firmware SET_CLOCK_STATE followed by GET_CLOCK_STATE.
A valid On state bit proves success.
If the bit stays Off, a checked nonzero GET_CLOCK_RATE reply also proves success.
Off with zero rate returns NotResponding for the local enable postcondition.
Firmware transaction errors are returned unchanged.
GPU clock rate changes require the GPU connection. Other clocks require Display.
GPU state requests return Unsupported. Use GPUPower for GPU transitions.
Metadata can query clock state through ClockGet without taking ownership.
ClockGet flags report the firmware state bit without the enable fallback.
They distinguish a known On or Off state from an unknown state.
A failed optional state query leaves the rate reply valid with StateKnown clear.
A zero rate alone does not establish whether the clock is enabled.
Every Pi clock reply must name the requested clock, or the call returns BadMessageID.
ClockSet returns NotResponding when the reply carries rate 0. ClockGet reports a zero rate as it is.
Display-role clock-off requests are refused because the console may use them.
RK3566, H700 and MT8189 return Unsupported for ClockSetState.
Use piegfxctl clock N on, off or state to set or query the state.
The get command also prints the state flags. Unknown state prints unknown.
RK3566 and H700 use the kernel's qualified fixed Mali clock profile.
The kernel owns domain transitions and the clock profile.
RK3566 also retains a supply vote. H700 leaves the fixed shared supply unchanged.
Mali off resets the GPU, which stops its jobs, and checks the job slots and address spaces before releasing PD_GPU.
V3D storage is released only after acknowledged isolation.
PIEGfx never reads the hub or core windows after an SMS power-off.
V3D DMA uses whole 4 KiB pages within the MMU reach and the 36-bit PTE limit.
The minimum 30-bit reach applies until a powered read verifies the width.
BCM2711 V3D off stops GMP and waits for its AXI transactions to drain.
Only then does it stop the bridges and assert reset.
A drain that does not finish within 100 ms retains the GPU.
The drain waits for the read and write counts, the active bits and CFG_BUSY.
Overflow, reset and violation flags do not hold it.
If a bridge stop timed out after a drain, a later power-off stops the remaining bridge and asserts reset.
With both bridges already stopped, power-off asserts reset without register access.
A bridge start that fails stops both bridges and asserts reset again.
A BCM2711 V3D whose GMP is stopped reports Unknown power.
BCM2712 V3D off resets the engine through the SMS before it stops the GMP in the hub window.
A job that was running when its client died is abandoned before the SMS power-off.
Power-off, power-on, the power state and fault reports use only the hub and SMS windows.
BCM2712 power-on needs a verified SMS power-off and no pending SMS resume.
Power-on keeps the GMP stopped until the MMU reads back cleared, whatever its state was at power-off.
Power-on waits 2 s after the last SMS power-off.
GPUPower On sleeps through that wait before it takes method ownership, so other methods run meanwhile.
The request checks the wait again inside, in case another power-off came first.
If PIEGfx did not make that power-off, as after a client's own SMS write, the 2 s start when PIEGfx first sees it.
A power-off made before PIEGfx started counts from the start, so the first PowerOn after a reload sleeps before ownership too.
The wait stays inside the method when the off time is only learned inside the request.
That happens when a PowerOn finds the state Unknown and powers V3D off first, or sees a client's own SMS power-off.
Other methods wait for that request.
PIEGfx never accesses the BCM2712 core0 window, and V3D retirement does not need it.
A core0 access faults the bus while the core is unclocked or held in reset.
The GPU client still maps core0, because job submission uses it.
Its register RPCs need the kernel's On state with both SMS states idle.
Every PIEGfx firmware call takes one firmware lock, and a V3D power request holds it throughout.
PIEGfx methods already run one at a time, so the lock adds no exclusion of its own.
Firmware calls from other kernel drivers, such as CPU frequency and thermal control, are serialized only per call.
They can run while V3D changes power state.
By default a V3D power request logs failures and one "V3D request end" line.
A Display or GPU close logs failures and one "close role result" line. A Metadata close logs that line only when it fails.
The boot-arg piegfx_trace=1 adds the phase lines of V3D requests, closes, interrupt detach and native verification.
With it, a firmware call inside a V3D power request logs its tag, clock, values and result, and a firmware call that had to wait logs the wait.
The boot-arg piegfx_v3d_dwell=MS sleeps MS after each BCM2712 V3D power phase and turns on piegfx_trace.
It is capped at 1500 ms. It is for finding a hang, not for normal use.
Display and Copy retain PD_VO only for their active ownership.
Failed retirement retains the required references.
Suspend admission stays with the kernel graphics manager.
Faulted domains return an error to affected clients.
PIEGfx preserves held references and makes no automatic reset, power or clock recovery attempt.
Display rejects register access and new register mappings after such an error.
Copy reports a failed presentation without accessing the source or copying pixels.
Interrupt disable, event queues and connection cleanup remain available.

Mali registers map only while power is confirmed On.
Power-off and reset revoke the mappings before changing hardware.
Fresh mappings are required after power-on or reset.
Failed transitions keep backing and the supply vote retained.
Confirmed Mali domain and clock faults revoke register mappings in an exclusive section.
Each controller drains the terminal platform fault once.
Repeated observations still return the fault without scheduling another revocation.
Shared calls record faults and drain before mappings are revoked.
Hardware client opens wait for active work and mapping revocation to finish.
Unsupported clock rates and transient errors without a fault keep the mapping.
The domain reference and backing remain held without a reset or power transition.

GetBootMode reads inherited console geometry without allocating storage.
VOP2 timing comes from the checked kernel boot handoff.
It includes porches, sync widths, polarity, panel and an independent handoff generation.
PIEGfx uses the one DSI output on VOP2 port 1. Other outputs that are not DSI are ignored.
A second DSI output, or a port 1 output without DSI, disables the Display role.
Every required known-field bit and the retained console storage must match.
The panel name is informational and empty when the kernel cannot identify it.
CheckedTiming remains available with an unknown panel name.
A name marked as known must be nonempty and terminated.
The piegfxctl boot command prints unknown for an empty panel name.
Unknown timing leaves the operation unavailable. Queries do not read live timing registers.
SetConsoleMode creates retained HVS console storage.
Complete display programming and a frame wait before ConsoleShown or ConsoleHidden.
ConsoleShown captures verified HVS recovery or restores the validated VOP2 boot image.
One table in PIEGfxVOP2.h lists every register VOP2 restoration writes and every register it verifies.
It covers every register the display owner writes. Nothing outside the written set is verified.
Normal VOP2 restoration first disables every window with routing unchanged.
It restores all five mixers' color and alpha controls in that first commit.
It waits and checks the disables before restoring the boot routing and console image.
If a display MMU has paging on, it then stalls that MMU, turns paging off and ends the stall.
A faulted or unresponsive MMU gets a force reset. Changed auxiliary controls refuse the restore.
It then waits again and verifies the console window, routing, gating and interrupt enables.
It also verifies the console port's mixers and that every other window is disabled.
Address, format and geometry of a disabled window are written but not verified.
Close runs that restoration once. The native verifier rewrites the late interrupt enables, then rechecks the console registers after a frame proof.
Panic replay stays write-only, except with display MMU paging on.
It then polls up to 50 ms for the configuration to latch and turns paging off if the auxiliary controls are unchanged.
NotifyDisplayDone forwards the Pi display completion notification.

ReleaseDisplay returns the verified restoration result before closing the connection.
It ends that connection's Display access and returns the same result on repeated calls.
Close the connection afterwards. Open a fresh Display connection to acquire access again.
IOServiceClose does not return native restoration failures.
The piegfxctl tool calls ReleaseDisplay before closing each Display connection.
Close and death recover supported console layouts at the active output timing.
VOP2 recovery preserves the current video-port controls, including standby.
It only sets back bit 15 of the console port's control, as read when PIEGfx started.
Recovery can fail while outputs stay stopped. It does not start them.
On the Pis, close and death first restore a saved console state or retarget to console or boot storage.
If neither exists and a running channel still shows client storage, each such channel gets an empty list and its background colour.
The channel keeps running at its timing, and the client storage is released instead of retained.
A Pi that booted without a framebuffer has no video console, and SetConsoleMode answers NotReady.
There, close releases native ownership without a restoration, so the next Display connection acquires it as usual.
The immutable kernel recovery image supplies all 53 registers from the SDK's named list.
Native verification translates each retained console page without wiring its mapping.
Missing or mismatched physical spans keep ownership retained and report the failing stage.
Its coverage, handoff generation, controller, port and enabled-window storage must match.
PIEGfx retains the boot console mapping with the checked image.
A missing or mismatched image returns an error. Live registers never replace it.
BCM2712 recovery preserves the live plane's fetch-storage fields.
The replacement reads at most as many bytes per line as the first pointer of that plane.
It bounds the drawing viewport, retires the old list, then publishes a linear console plane.
Panic restoration writes a validated saved image without allocation.
It waits only to turn off display MMU paging on RK3566.
Unsupported layouts and changed timing can prevent visibility.

## H700 display (DE33)

On the RG40XX H, Display connections drive the DE33 mixer through DE33Submit and DE33GetState.
DE33 regions are never mappable and refuse register RPCs.
The display engine and LCD0 nodes match only the compatibles pie,sun50i-h616-de33 and pie,sun50i-h616-tcon-lcd.
Native ownership needs the kernel's checked boot display.
pie_boot_display_get(0) must answer DE33 mixer 0 on LCD0 port 0 as RGB, with checked registers and a known mode, clock, polarity, format and framebuffer.
pie_boot_display_recovery_get(0) must return the DE33_FULL image with the same generation and the 44 expected offsets.
The boot mode, pixel clock, porches, polarity and generation come from that answer.
The write windows below were measured for one mode, so the answer must give exactly that mode.
It is 640x480 XRGB8888 with stride 2560 at 24 MHz, horizontal porch, sync and porch 84, 20 and 26, vertical 27, 4 and 11, and positive syncs.
PIEGfxDE33BootModeQualified() in PIEGfx.h is that check, and pie-gpud's sunxide backend uses the same function.
Any other mode keeps Copy, even one with the same totals and frame time.
Kernels without the H700 boot display handoff answer ENODEV, which also keeps Copy.
PIEGfx then captures the boot console profile: SRAM C with the display, DE and LCD0 clocks, TCON TOP routing, LCD0 timing and the UI6 console plane.
The live mixer words must equal the kernel's recovery image.
It then guards SRAM C, the mixer words it does not write and each CCU word with exactly the bits the kernel holds for the display.
Those are the video and DE PLLs without their lock bit, the DE clock and bus, the IOMMU bus gate and reset, the TCON TOP bus, the LCD0 clock, and the LCD0 gate and reset.
The IOMMU must stay in reset, so it cannot translate DE33 reads.
PLL lock status, LCD1 gates and the HDMI, LCD1 and TV clocks belong to their own drivers and are not guarded.
A changed guard latches a fault. A faulted DE33 refuses submits, keeps native ownership and quarantines Display storage until reboot.
Native ownership starts the LCD0 vblank observer and needs two observed vblanks.
The observer clears the vblank cause, counts frames and delivers client events on the LCD0 interrupt line.
A primary-address flip is written between lines 3 and 515. Other plans are written in lines 480 to 515.
A write starts only if it can finish by line 517. The estimate is 10 us plus 1 us per word, rounded up to whole lines.
That estimate still needs a device measurement. With piegfx_trace set, every commit logs its lines and word count.
Disables are written first: a layer's ATTR going off and the cleared blender enable bits.
A layer that stays on but changes its size or channel size is also turned off first. Its blender pipe is turned off before the layer, and both are turned back on last.
Then geometry and addresses. A layer that stays on, moves and changes only its pitch gets its address first when its read extent grows, and last when it shrinks.
Layer ATTR words, routing, premultiply and the blender enables are written last.
So a torn frame shows the old layer or no layer, not a new address with an old extent.
The submitter waits for the line outside the method section. Past the window it sleeps until the LCD0 vblank.
Before the window it sleeps to an absolute deadline 0.5 ms before the first line and spins from there.
A late wakeup still works while the window stays open for the write's length, about 1 ms.
With piegfx_trace set, the wake line is logged after the next submit attempt, never between the line read and the write.
SRAM C is checked again under the DE33 lock right before the writes.
Any write that runs past the latch edge applies one vblank later and counts in missedWindows.
So does a submit that reaches no window within two frames; it returns Busy.
A submit that other methods held past two frames also returns Busy. It is logged, but not counted in missedWindows.
Stopping the observer, a fault and a vblank seen by another thread wake a waiting submitter.
A failed line read ends the wait at the two-frame deadline.
Replaced storage retires at the vblank that applies the plan.
Release checks the tracked live and retiring spans and decodes all 16 hardware layer slots, then checks SRAM C again.
Close restores the captured console image in the blanking window, waits for it to settle and releases ownership.
Copy is the fallback when the DE33 profile is not captured.

## Adreno 650 on the SM8250

PIEGfx offers the GPU by default. Use the boot argument `piegfx_adreno=0` to disable it.
The device tree must enable the GPU, its management unit and the translation unit.
The first range of the management unit must end before the clock controller at `0x3D90000`.
If discovery fails, console Copy and panel rotation remain available.

`GetInfoExtended` lists target 6 for Metadata and GPU.
Negotiate `kPIEGfxExtensionAdreno` on the GPU connection.
The kernel controls the clocks, power domains, address translation and secure firmware calls.
The client supplies page tables and the zap shader. It loads the other firmware itself.
See [PIEGfx.h](include/PIEGfx.h) for the call order.
The GPU runs at its lowest speed. Reset is unsupported.

With the GPU service stopped, `piegfxctl adreno state` shows power, the last power step,
the zap result and the last translation fault.
`piegfxctl adreno power` turns power on and off once without running a job.
Give it a count from 1 to 100000 to repeat. It stops at the first error or new fault.
Let it finish. If Ctrl-C ends it while power is on, the GPU stays off until the system starts again.

Stop the management unit, turn power off, then close the GPU connection.
If the connection ends with power on, the kernel takes back the mappings.
It halts the command processor and resets the management unit.
It stops the bus from the cores outwards, then cuts off memory and power.
The waits take at most about half a second.
The log gives the halt times and a mask of missing replies.
If neither isolation nor power loss is confirmed, the kernel keeps the memory.
After this forced stop the GPU stays off until the system starts again.
Power off waits up to 5 ms for the cores to lose power.
If they still have power, it takes the same steps.
The GPU can then start again if the bus replied and memory and power are off.
A late vote or cores that give no reply do not keep it off.
If it stays off, power off returns NotPermitted.
The log says so. Reloading the extension does not clear the restriction.
The same holds after a secure firmware call that does not finish in two seconds.
The kernel then keeps the zap shader's header buffer.
The log shows the state of the cores and the votes for the first eight times power goes off.

## MT8189 display

On the Lenovo Chrome 14M8911 the boot console feeds the panel through overlay unit 0.
PIEGfx uses the enabled mediatek,mt8189-disp-ovl node with one register range and one interrupt.
The panel link has no separate range in the board description.
PIEGfx checks its timing at 0x14017000 on this board only.
It leaves the panel timing, clocks and routing alone.
It acknowledges panel underflow and counts it in OVLGetState.
Clients cannot map the overlay registers or use register calls on them.

Only the boot console alone at 1920 by 1200 and 60 Hz qualifies.
PIEGfx checks the layer, address, stride and panel timing.
It checks again after two frame starts before taking ownership.
It cannot read the pixel clock.
A missing or unexpected unit, a different panel mode or an unavailable interrupt leaves Copy in place.
The GPU can still open. After a failed Display open the kernel waits up to 200 ms for two frame ends.
It then gives the console back to Copy. Copy may need another try.
If the frame ends do not come, the next Display open tries again.

GetInfoExtended lists OVL as target 5. Negotiate extension bit 6 on the Display connection.
Use OVLGetState for the generation and ownership. Use increasing nonzero tokens with OVLSubmit.
A full plan has a full-screen XRGB8888 primary, two optional overlays and an optional HUD.
The overlays and HUD accept XRGB8888 or premultiplied ARGB8888.
All planes are unscaled and fit the screen. There is no 10-bit or AFBC support.
Storage must be one physically contiguous segment below 4 GiB.
A HUD-only plan keeps the primary and both overlays from the last full plan.

Writes start on lines 2 through 1183.
A layer that goes off loses its source bit first, then its fetch enable and address.
A layer that comes on gets its address and size first, then its fetch enable, then its source bit.
A layer that changes its size or pitch goes off and on again in the same write.
If a frame starts in between, the layer is missing for one frame. A new address alone keeps it on.
The frame-start interrupt applies the plan and retires the storage it replaced.
A late write counts in missedWindows and waits one more frame. The log names the first eight.
Close first shows the console alone, then restores the disabled layers.
An unexpected register change or a failed restore latches a fault.
PIEGfx refuses further plans and holds native ownership and Display storage.
After a fault the console and Copy cannot return until reboot.

## Common console copies

PIEBootFramebufferController accepts a linear XRGB8888 IOSurface Mach right.
Its kernel claim validates the current console geometry.
Present finishes a synchronous CPU copy and permits source reuse.
It provides no vblank guarantee and can tear.
Native destinations may be XRGB8888 or RGB565.

Copy connections can remain open while Display owns the hardware.
GetInfo and Refresh query the console binding generation.
SetGraphics and Present require that generation.
SetGraphics with zero drains copying and releases the claim before native acquisition.
A stale request returns kPIEBootFramebufferStale and requires an explicit refresh.
Map the Copy event queue for per-presentation completion results and sequences.
Present retains its IOSurface only until the synchronous call returns.

ReleaseDisplay revokes mappings, retires its memory and requests verified native restoration.
The verifier checks the actual console storage, frame completion and register readback.
Success publishes a fresh binding for Copy. Failed restoration retains native ownership.
ReleaseDisplay returns the error and keeps its saved result available after service stop.
A later Display connection can retry recovery without nesting the retained native reference.
Service stop makes a last attempt, then releases retained native ownership and its controller reference.
On VOP2 a failed last restore is logged. The panic hook cannot outlive the kext, so ownership is still released.
Copying then stays unavailable until a later verified restoration. Quarantined memory keeps the controller.
GPU and metadata connections remain independent of Copy.

## Tools

`piegfxctl` lists resources through Metadata by default.
It selects a hardware role for register, interrupt, allocation, power and console commands.
Run `piegfxctl` with an invalid command to print its usage.
`wait` needs a hardware interrupt cause enabled by the display or GPU owner.

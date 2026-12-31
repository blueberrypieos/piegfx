/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */
#ifndef _PIEGFX_H_
#define _PIEGFX_H_

#include <stdint.h>

/* Usage: open Metadata for queries, Display for native display ownership, or
 * GPU for GPU hardware. Only administrators may open these clients. Metadata
 * is nonexclusive. Display and GPU each have one independent exclusive slot.
 * The separate PIEBootFramebufferController supplies the Copy client.
 * Discovery ordinals enumerate only the role's resources. Use each returned
 * index for register batches, mappings and interrupt controls. Indices may
 * contain gaps. Metadata sees the full inventory and cannot map memory.
 * Each hardware client owns its event queue, handles and revocable mappings.
 * Memory types are EventQueue, RegionBase + region.index and BufferBase + handle.
 * Clear the hardware cause before AckInterrupt. Client delivery stays masked
 * until acknowledged. Drain the shared queue after each notification.
 * During VOP2 retirement the kernel may arm private frame observations and
 * clear frame-start causes.
 * Pending configuration commits restart the two-frame proof within the
 * original bounded wait. Frames before the commit clears do not prove retirement.
 * A kernel timer check gives up after two such frame starts in a row.
 * An enabled cluster window blocks every VOP2 release.
 * Enabled client events still use their current masks, pending state and
 * acknowledgement. Additional observations while pending update the count;
 * they do not create a second event before acknowledgement.
 * Register RPCs retain INTR_EN changes during a private VOP2 wait and expose
 * the client mask on reads. An RPC clear observes private frame starts first.
 * A wait ends by restoring only the INTR_EN bits the kernel changed. Bits
 * written directly during the wait keep their hardware value. After a
 * retirement wait frame start stays enabled, since a direct enable during the
 * wait looks like the kernel's own. Disable it when an unwanted frame start
 * arrives.
 * Client interrupt controls never disable the private observation source.
 * AllocateBuffer requires exactly one of WriteCombined or Cached. Contiguous
 * is optional. MemoryInfo.cachePolicy reports the effective mapping policy.
 * SyncBuffer cleans CPU writes before DMA or invalidates after completed DMA.
 * Cache maintenance may clean and invalidate together. Do not dirty a range
 * while the device owns it. WC storage needs only the completion barrier.
 * Use storage only on its declared target. Import a shared surface for each
 * additional target before programming that engine. Shared imports retain the
 * union of their engine references until every relevant engine retires.
 * HVS releases can prove an unrelated object safe only with bounded stable
 * lists ending in END. Live planes must be unflipped linear RGB565 or
 * XRGB8888 in console component order. Unity and supported scaled prefixes
 * are accepted. GEN6 inactive records are skipped by their bounded length.
 * GEN5 color-key planes, GEN6 RGB transforms, unsupported alpha masking,
 * line skipping, tiled storage and undecodable records block release even
 * when an address appears unrelated. Such a live plane blocks releases
 * until display programming changes to a supported layout or proves idle.
 * With all VOP2 outputs stopped, release requires disabled windows and other
 * DMA sources, completed configuration and both display MMUs without paging,
 * faults or stalls. With NoIOMMU, stopped ports and disabled windows prove
 * idle without MMU idle or replay bits. Otherwise both MMUs must also report
 * idle and replay-empty. Pending DMA, faults or stalls keep the handles Busy.
 * Serialize direct MMIO, memory release, power transitions and cache operations.
 * Also serialize direct MMIO with ConsoleShown verification and restoration.
 * Buffer release and console storage changes exclude register RPCs through
 * their final check and commit. ConsoleShown may admit Display register RPCs.
 * Release calls keep Busy handles intact. Remove GPU PTEs and finish jobs and
 * flips first. ReleaseMemoryBatch validates every handle before observing
 * hardware, then returns per-entry results. Each Busy entry names its cause:
 * Engines, Display, V3DRetirement, V3DState, V3DPageTable, V3DScratch,
 * V3DGMP, MaliRetirement, MaliPageTable, MaliFault or MaliFlush. Other
 * entries have cause None. With the V3D MMU disabled, the kernel stops the
 * GMP and waits for it to drain before it releases V3D storage, then restores
 * the GMP configuration. Console handles cannot be released.
 * GPUPower takes device and PowerOn, PowerOff or PowerReset scalars.
 * A BCM2712 V3D PowerOn first sleeps until 2 s after the last known SMS
 * power-off, without excluding other methods. A power-off that the request
 * itself makes or first observes is waited out inside the method.
 * GPUPowerState takes a device and returns Off, On or Unknown.
 * Mali reports On only while its registers are accessible and Off only once
 * retired. An unprepared Mali target returns Unknown. Queries never acquire console
 * ownership. Clock operations use the generic clock IDs.
 * ClockSetState enables a Display-role Pi clock and returns effective On.
 * After valid enable and state replies, an On bit proves success. If the
 * state bit is Off, a checked nonzero rate reply also proves effective On.
 * Off with zero rate returns NotResponding. This local enable failure does
 * not report an engine fault. Firmware transaction errors are returned unchanged.
 * GPU clock state requests are Unsupported. Use GPUPower for GPU transitions.
 * Off is NotPermitted because the console may use the Display-role clocks.
 * ClockGet flags report the firmware state bit, without the enable fallback.
 * They report StateKnown and StateOn when firmware state is available.
 * A Pi firmware reply for another clock returns BadMessageID. ClockSet
 * returns NotResponding for a reply with rate 0.
 * Without StateKnown the clock state is unknown, independently of its rate.
 * RK domain faults return NotReady. Held references stay retained. These
 * errors never trigger automatic recovery.
 * Confirmed Mali faults revoke register mappings after active calls drain.
 * Clock errors without a domain fault keep existing register mappings.
 * GetBootMode queries inherited geometry without allocating console storage.
 * CheckedTiming selects the handoff timing, port and polarity fields.
 * The panel name is informational and empty when unknown. CheckedTiming does
 * not require a panel name. A known name is nonempty and terminated.
 * Its generation describes immutable boot state, independently of Copy bindings.
 * Unknown timing is unavailable. It never proves current scanout or retirement.
 * SetConsoleMode allocates retained WC console storage on HVS. Complete the
 * display programming and frame wait before ConsoleShown or ConsoleHidden.
 * ConsoleShown publishes verified recovery. On VOP2 it restores the boot image.
 * SetGraphics suppresses text while graphics owns the screen. NotifyDisplayDone
 * sends the display completion notification on the Pi firmware interface.
 * Close and death revoke mappings, retire relevant engines and recover the
 * console. Unproved retirement quarantines backing until a later check proves
 * its engines idle. Console restoration, client open and close, display
 * commits, DE33 plans and a bounded timer retry the check. The controller property
 * PIEGfxRetainedMemory reports the quarantined Count and Bytes.
 * ReleaseDisplay takes no arguments and returns the verified native-release
 * result before IOServiceClose. It revokes mappings, drains interrupts and
 * retires this Display connection. Success restores the console and releases
 * native ownership. Failed restoration retains ownership and the controller.
 * A failed power release keeps its reference. Repeating ReleaseDisplay returns
 * the saved result, including after service stop. Close finishes connection
 * teardown. Open a new Display connection before using display hardware again.
 * IOServiceClose does not report restoration errors. Use ReleaseDisplay for
 * an explicit release result. Close and task death remain fallback cleanup.
 * Recovery preserves current output timing and never enables disabled outputs.
 * VOP2 recovery requires the immutable kernel register image to match the
 * boot handoff generation, controller, port and retained framebuffer storage.
 * It turns off display MMU paging once the windows have latched off.
 *
 * GetInfo keeps four targets. GetInfoExtended lists up to five, including
 * DE33, and the extensions this kernel offers. NegotiateExtensions takes the
 * wanted extension bits and returns the granted ones for this connection.
 * Unknown bits are not granted. Target DE33 needs the DE33 extension on the
 * connection before AllocateBuffer or ImportSurface accepts it. DE33 storage
 * must be one contiguous segment inside the board's DMA aperture.
 * DE33 regions are never mappable and refuse register RPCs. Use DE33Submit
 * and DE33GetState. GetBootMode gives the DE33 region in regionIndex and the
 * LCD0 interrupt in interruptIndex. The kernel clears the LCD0 vblank cause
 * itself; AckInterrupt only rearms client delivery. Every vblank the kernel
 * observes is delivered, including one a submit observes first. Each Display
 * connection starts the line disabled, with no pending event and a zero count.
 * DE33Submit takes a complete plan: primary, overlay and HUD planes, each with
 * a handle, byte offset of its first pixel, pitch, format, size and position.
 * Set HUDOnly to change only the HUD plane. Tokens must increase. Generation
 * and ownership must match DE33GetState. A plan that changes only the
 * primary plane's address is written between lines 3 and 515. Other plans,
 * and the first plan after ownership is taken, are written inside the
 * vertical blanking window, lines 480 to 515. A write starts only early
 * enough to finish by line 517 for its number of words. Disables are written
 * first, and layer and blender enables last. The kernel waits for the line
 * outside its method section, so GPU calls are not held up meanwhile.
 * A plan is applied at the first vblank after it was written. Any write that
 * runs past the latch edge is applied one vblank later, and the frame between
 * may show part of it. It counts in missedWindows. Storage a plan replaced is
 * retired at the vblank that applies the plan. A returned Busy means that
 * nothing was written. Too many replaced spans may await retirement, which
 * is not counted. Or no window was reached within two frames, which counts
 * in missedWindows. Or other methods held the submit past two frames, which
 * is only logged. Wait for a vblank and resubmit. IOError means a register write, readback or
 * guard check failed. It latches a fault, and every later submit returns
 * IOError. The DE33State output is valid only on Success, because a failed
 * call returns no output. After any other result, call DE33GetState before
 * deciding whether to retry. Release storage only after DE33GetState reports
 * its replacement token retired.
 *
 * The PlaneFormats flag of target HVS says which planes the release check and
 * the recovery can read: RGB565, the 8888 and 2101010 formats in both channel
 * orders, NV12, NV16, YUV420 and, on BCM2712, P010. Without the flag show only
 * RGB565, XRGB8888 and ARGB8888. While any other plane is in a list, every
 * release of storage that the HVS can reach returns Busy.
 *
 * The MaliAddressSpaces extension is offered to GPU connections with a
 * prepared Mali. With it, ReleaseMaliMemoryBatch releases Mali storage while
 * other address spaces, or the one that used it, stay live. Each entry names
 * in addressSpaces every Mali address space whose page tables or TLB could
 * still reach that handle. Remove its PTEs and finish the jobs that used them
 * first. The kernel locks and flushes each named, programmed address space
 * with FLUSH_MEM. Storage holding the root table of a programmed address space
 * stays Busy, as does storage named for a space with a pending MMU fault or a
 * flush that does not finish. Mali off and retired, or no programmed address
 * space and no active job slot, proves every handle idle. Other release calls
 * keep that whole-device proof. Handles must be Mali storage. Unused entries
 * must be zero.
 *
 * The GPUSuspend extension is offered to GPU connections with a prepared
 * RK3566 Mali. Before a system suspend the kernel posts an event with index
 * kPIEGfxEventGPUSuspend and a new sequence in count. Stop new jobs, finish or
 * fail back every job, mask the Mali interrupts, disable the interrupt lines
 * and unmap the Mali registers. Then call GPUSuspendAck with the sequence and
 * 0. Pass 1 to refuse. The kernel waits 1.5 s for the answer and refuses the
 * suspend without it. After an answer of 0 it revokes the Mali mappings,
 * disables the Mali lines and checks that no address space is active. From
 * the suspend event to the resume, GPUPower On and Reset answer Busy; retry
 * after the resume. After the quiesce GPUPower answers Busy for Off too, the
 * Mali power state reads Unknown, and Mali mappings, register RPCs and
 * EnableInterrupt are refused. A Mali AckInterrupt on a disabled line, or
 * during the suspend or a GPUPower operation, only clears the pending event.
 * Enable the line again afterwards. A Busy power or clock call while
 * the kernel's GPU state is suspended is not a failure, even before the
 * suspend event. The resume event has index
 * kPIEGfxEventGPUResume and the same sequence in count. It follows every
 * suspend event, whatever the answer. Flag kPIEGfxResumeReset in reserved
 * means the GPU was powered off and kept no state. Flag kPIEGfxResumeLost
 * means the GPU faulted or its state is unknown; treat it as a lost device.
 * Otherwise reset the GPU, map its registers and enable the lines again
 * before new jobs. A GPUSuspendAck for an old sequence, or one that comes
 * after the wait ended, returns Aborted. The kernel refused that suspend.
 *
 * The DisplayResume extension is offered to display connections with the
 * RK3566 VOP2. The display controller loses its registers in a system
 * suspend. After each wake the kernel posts an event with index
 * kPIEGfxEventDisplayResume and a new sequence in count. When video port 1
 * has left standby, commit every window again, enable the frame start
 * interrupt again, and finish any commit that was in flight.
 *
 * MemoryLimit reads or sets how much memory a GPU connection may hold in
 * buffers and imports together. A connection starts with
 * kPIEGfxClientMemoryLimit. Pass 0 to read, or a new limit in bytes, a
 * multiple of kPIEGfxMappingPageSize. The outputs are the limit in force, the
 * largest limit the kernel accepts and the bytes held. The largest limit is
 * half of the RAM, at most 4 GiB and at least kPIEGfxClientMemoryLimit. A new
 * limit applies to the next allocation or import. A limit below the bytes held
 * frees nothing. New storage is refused until enough is released. One buffer
 * or import stays at most kPIEGfxClientMemoryLimit. A kernel without this
 * method returns Unsupported.
 *
 * The MT8189 offers Display and GPU on supported boards. The SM8250
 * offers GPU when GetInfoExtended lists Adreno. Display returns NotReady
 * on the SM8250. The boot argument piegfx_adreno=0 disables Adreno.
 * The controller has the number property kPIEGfxDisplayRotationKey when the
 * device tree says how the panel is mounted: 0, 90, 180 or 270 degrees
 * counter-clockwise, as "rotation" of the panel binding. With 270 the panel's
 * left side is up. Turn the picture clockwise by the same angle, so that it is
 * upright.
 *
 * OVL uses the same plane and state layout as DE33. The plan adds a second
 * overlay before the HUD. Negotiate OVL before submitting or using target 5.
 * Use targetCount to walk the targets in GetInfoExtended. Its array still
 * holds five entries. Use kPIEGfxTargetLimit to index storage by device.
 *
 * Negotiate kPIEGfxExtensionAdreno on a GPU connection before using
 * methods 43 to 46 or allocating or importing Adreno memory. GetInfoExtended
 * lists Adreno as target 6.
 * The kernel controls clocks, power domains, translation and secure calls.
 * GPUPower On starts CX, clocks and translation with the tables set so far.
 * The management unit then powers the cores. Register access and mappings
 * require power. GPUPower Off revokes mappings and cuts off memory before
 * turning both domains off. Timeout from Off means a domain stayed on.
 * If both the cut of memory and a domain fail, Off returns NotReady, power
 * is Unknown and memory may still be in use. If only the cut of memory
 * fails, Off returns Success when the cores had lost power by themselves,
 * else NotPermitted. The log and powerStep name the failure.
 * PowerReset is unsupported.
 * Turn power off before closing the connection. If it ends with power on,
 * GPUPower On returns NotPermitted until the system starts again.
 * Stop the management unit before GPUPower Off. If the cores still have
 * power after 5 ms, the kernel halts the bus first. The GPU then stays off
 * if the bus gives no reply, or if memory or power is not confirmed.
 * It also stays off after a secure call that does not finish in two seconds.
 * Off returns NotPermitted when it leaves the GPU off until the restart,
 * also if a domain stayed on. A second Off returns Success, and On still
 * returns NotPermitted.
 *
 * AdrenoTable takes a space and the bus address of a top-level table in an
 * Adreno buffer on this connection. Use 4 KiB pages and 48-bit addresses.
 * Pass zero to disable the space. Access without a table faults. Driver
 * covers the upper half of GPU addresses. Client covers the lower half.
 * The GPU can switch the Client table. GMU has its own space.
 * AdrenoFlush takes a space and waits for all cached translations and
 * accesses to drain. Release also flushes. Finish jobs and remove their
 * storage from every table first. An active top-level table stays Busy.
 *
 * AdrenoZap takes a Cached Adreno buffer handle and the zap file length.
 * Power the cores first. The secure firmware checks and starts the shader.
 * A refusal is final until the system starts again.
 * Wait for success before starting work.
 * AdrenoGetState returns the power step, zap result and last translation
 * fault. The GPU node lists command database entries in pie,cmd-db-names,
 * big-endian cells in pie,cmd-db-addresses and data in pie,cmd-db-NAME.
 *
 * Reserved numbers belong to drivers that this version does not have. Methods
 * return Unsupported, and the extensions are never granted. Do not use them
 * for anything else. DPU is reserved for the SM8250 display.
 * Methods 36 to 40 and extension bits 4 and 5 are
 * taken for sound, HDMI and Y'CbCr windows. PIEGPU_USER_ADRENO of piegpu is
 * 64, and 32 is video.
 */

#define kPIEGfxControllerClass          "PIEGfxController"
#define kPIEGfxABIVersion               1U
#define kPIEGfxPathSize                 256U
#define kPIEGfxCompatibleSize           128U
#define kPIEGfxMappingPageSize          16384U
#define kPIEGfxQueueEntries             256U
#define kPIEGfxMaxRegisterCount         64U
#define kPIEGfxClientMemoryLimit        (256ULL * 1024ULL * 1024ULL)
#define kPIEGfxMaxMemoryObjects         16384U
#define kPIEGfxMaxReleaseMemoryBatch    64U
#define kPIEGfxMaxSegmentsPerCall       128U
#define kPIEGfxMaxConsoleChannels       3U
#define kPIEGfxMaxConsoleWords          512U
#define kPIEGfxRetainedMemoryKey        "PIEGfxRetainedMemory"
#define kPIEGfxRetainedCountKey         "Count"
#define kPIEGfxRetainedBytesKey         "Bytes"

enum {
	kPIEGfxMetadataClient = 0,
	kPIEGfxDisplayClient = 1,
	kPIEGfxGPUClient = 2,
	kPIEGfxCopyClient = 3,
	kPIEGfxEventQueue = 0,
	kPIEGfxRegionBase = 0x1000,
	kPIEGfxBufferBase = 0x10000,
};

enum {
    kPIEGfxRoleMetadata = 1U << kPIEGfxMetadataClient,
    kPIEGfxRoleDisplay = 1U << kPIEGfxDisplayClient,
    kPIEGfxRoleGPU = 1U << kPIEGfxGPUClient,
    kPIEGfxRoleCopy = 1U << kPIEGfxCopyClient,
    kPIEGfxRoleHardware = kPIEGfxRoleDisplay | kPIEGfxRoleGPU,
    kPIEGfxRoleAll = kPIEGfxRoleMetadata | kPIEGfxRoleHardware,
};

enum {
	kPIEGfxSoCBCM2711 = 2711,
	kPIEGfxSoCBCM2712 = 2712,
	kPIEGfxSoCRK3566 = 3566,
	kPIEGfxSoCH700 = 700,
	kPIEGfxSoCSM8250 = 8250,
	kPIEGfxSoCMT8189 = 8189,
};

enum {
    kPIEGfxConditionConsoleRecovery = 1U << 0,
    kPIEGfxTargetAvailable = 1U << 0,
    kPIEGfxTargetRetirementReady = 1U << 1,
    kPIEGfxTargetReachVerified = 1U << 2,
    kPIEGfxTargetPlaneFormats = 1U << 3,
};

enum {
    kPIEGfxGetInfo = 0,
    kPIEGfxGetRegion = 1,
    kPIEGfxGetInterrupt = 2,
    kPIEGfxGetBootMode = 3,
    kPIEGfxReadRegisters = 4,
    kPIEGfxWriteRegisters = 5,
    kPIEGfxMaskedWriteRegisters = 6,
    kPIEGfxEnableInterrupt = 7,
    kPIEGfxDisableInterrupt = 8,
    kPIEGfxAckInterrupt = 9,
    kPIEGfxAllocateBuffer = 10,
    kPIEGfxFreeBuffer = 11,
    kPIEGfxImportSurface = 12,
    kPIEGfxReleaseSurface = 13,
    kPIEGfxGetSegments = 14,
    kPIEGfxSyncBuffer = 15,
    kPIEGfxReleaseMemoryBatch = 16,
    kPIEGfxGPUPower = 17,
    kPIEGfxGPUPowerState = 18,
    kPIEGfxClockGet = 19,
    kPIEGfxClockSet = 20,
    kPIEGfxClockRange = 21,
    kPIEGfxSetConsoleMode = 22,
    kPIEGfxSetGraphics = 23,
    kPIEGfxConsoleShown = 24,
    kPIEGfxConsoleHidden = 25,
    kPIEGfxNotifyDisplayDone = 26,
    kPIEGfxReleaseDisplay = 27,
    kPIEGfxClockSetState = 28,
    kPIEGfxGetInfoExtended = 29,
    kPIEGfxNegotiateExtensions = 30,
    kPIEGfxDE33Submit = 31,
    kPIEGfxDE33GetState = 32,
    kPIEGfxReleaseMaliMemoryBatch = 33,
    kPIEGfxGPUSuspendAck = 34,
    kPIEGfxMemoryLimit = 35,
    kPIEGfxOVLSubmit = 41,
    kPIEGfxOVLGetState = 42,
    kPIEGfxAdrenoZap = 43,
    kPIEGfxAdrenoTable = 44,
    kPIEGfxAdrenoFlush = 45,
    kPIEGfxAdrenoGetState = 46,
    kPIEGfxMethodCount = 47,
};

enum {
	kPIEGfxReleaseCauseNone = 0,
	kPIEGfxReleaseCauseEngines = 1,
	kPIEGfxReleaseCauseDisplay = 2,
	kPIEGfxReleaseCauseV3DRetirement = 3,
	kPIEGfxReleaseCauseV3DState = 4,
	kPIEGfxReleaseCauseV3DPageTable = 5,
	kPIEGfxReleaseCauseV3DScratch = 6,
	kPIEGfxReleaseCauseV3DGMP = 7,
	kPIEGfxReleaseCauseMaliRetirement = 8,
	kPIEGfxReleaseCauseMaliPageTable = 9,
	kPIEGfxReleaseCauseMaliFault = 10,
	kPIEGfxReleaseCauseMaliFlush = 11,
	kPIEGfxReleaseCauseAdrenoRetirement = 12,
	kPIEGfxReleaseCauseAdrenoPageTable = 13,
	kPIEGfxReleaseCauseAdrenoFlush = 14,
	kPIEGfxReleaseCauseCount = 15,
};

static inline const char *
PIEGfxReleaseCauseName(uint32_t cause)
{
	static const char *const names[kPIEGfxReleaseCauseCount] = {
		"none", "engines", "display", "v3d-retirement", "v3d-state", "v3d-page-table",
		"v3d-scratch", "v3d-gmp", "mali-retirement", "mali-page-table", "mali-fault", "mali-flush",
		"adreno-retirement", "adreno-page-table", "adreno-flush",
	};
	return cause < kPIEGfxReleaseCauseCount ? names[cause] : "invalid";
}

typedef struct {
    uint32_t active, frontPorch, sync, backPorch;
} PIEGfxDisplayAxis;

typedef struct {
    uint32_t version, size;
    uint64_t pixelClockHz;
    uint32_t regionIndex, interruptIndex, flags, reserved;
    uint32_t width, height, stride, format;
    uint64_t generation;
    PIEGfxDisplayAxis horizontal, vertical;
    uint32_t port, connector, hsyncPolarity, vsyncPolarity;
    char panel[64];
} PIEGfxBootMode;
#define kPIEGfxBootModeNoIOMMU 1U
#define kPIEGfxBootModeCheckedTiming 2U
#define kPIEGfxBootConnectorDSI 1U
#define kPIEGfxBootConnectorRGB 2U
#define kPIEGfxBootConnectorEDP 3U
#define kPIEGfxBootSyncPositive 1U
#define kPIEGfxBootSyncNegative 2U

enum {
	kPIEGfxConsoleRGB565 = 16,
	kPIEGfxConsoleXRGB8888 = 32,
};

enum {
	kPIEGfxOff = 0,
	kPIEGfxOn = 1,
	kPIEGfxUnknown = 2,
};

enum {
	kPIEGfxRegionMappable = 1U << 0,
};

enum {
	kPIEGfxTargetV3D = 0,
	kPIEGfxTargetMali = 1,
	kPIEGfxTargetHVS = 2,
	kPIEGfxTargetVOP2 = 3,
	kPIEGfxTargetCount = 4,
	kPIEGfxTargetDE33 = 4,
	kPIEGfxExtendedTargetCount = 5,
	kPIEGfxTargetOVL = 5,
	kPIEGfxTargetAdreno = 6,
	kPIEGfxTargetLimit = 7,
};

enum {
	kPIEGfxExtensionDE33 = 1U << 0,
	kPIEGfxExtensionMaliAddressSpaces = 1U << 1,
	kPIEGfxExtensionGPUSuspend = 1U << 2,
	kPIEGfxExtensionDisplayResume = 1U << 3,
	kPIEGfxExtensionOVL = 1U << 6,
	kPIEGfxExtensionAdreno = 1U << 7,
	kPIEGfxExtensionsKnown = kPIEGfxExtensionDE33 | kPIEGfxExtensionMaliAddressSpaces | kPIEGfxExtensionGPUSuspend |
	    kPIEGfxExtensionDisplayResume | kPIEGfxExtensionOVL | kPIEGfxExtensionAdreno,
	kPIEGfxMaliAddressSpaceMask = 0xffffU,
};

enum {
	kPIEGfxBufferContiguous = 1U << 0,
	kPIEGfxBufferWriteCombined = 1U << 1,
	kPIEGfxBufferCached = 1U << 2,
	kPIEGfxCacheWriteCombined = 1,
	kPIEGfxCacheCached = 2,
	kPIEGfxCacheInhibited = 3,
	kPIEGfxCacheWriteThrough = 4,
	kPIEGfxCacheCachedInner = 5,
	kPIEGfxSyncClean = 1,
	kPIEGfxSyncInvalidate = 2,
	kPIEGfxMemoryContiguous = 1U << 0,
};

enum {
	kPIEGfxSurfaceID = 0,
	kPIEGfxSurfacePort = 1,
};

enum {
    kPIEGfxClockCore = 0,
    kPIEGfxClockGPU = 1,
    kPIEGfxClockM2MC = 2,
    kPIEGfxClockPixelBVB = 3,
    kPIEGfxClockDisplay = 4,
    kPIEGfxClockCount = 5,
    kPIEGfxPowerOn = 0,
    kPIEGfxPowerOff = 1,
    kPIEGfxPowerReset = 2,
    kPIEGfxNoncoherent = 0,
    kPIEGfxCoherent = 1,
};

enum {
	kPIEGfxDPUSubmit = 47,
	kPIEGfxDPUGetState = 48,
	kPIEGfxReservedMethodFirst = kPIEGfxDPUSubmit,
	kPIEGfxReservedMethodEnd = 49,
	kPIEGfxTargetDPU = 7,
	kPIEGfxExtensionDPU = 1U << 8,
	kPIEGfxExtensionsReserved = kPIEGfxExtensionDPU,
};

#define kPIEGfxDisplayRotationKey "PIEDisplayRotation"

typedef struct {
    uint32_t device, roles;
    uint64_t dmaAddressMask;
    uint32_t coherency, flags;
} PIEGfxTarget;
typedef struct PIEGfxInfo {
    uint32_t version, size, soc, regionCount;
    uint32_t interruptCount, targetCount, conditions, reserved;
    PIEGfxTarget targets[kPIEGfxTargetCount];
} PIEGfxInfo;
#define kPIEGfxInfoExtendedVersion 2U
typedef struct PIEGfxInfoExtended {
    uint32_t version, size, soc, regionCount;
    uint32_t interruptCount, targetCount, conditions, extensions;
    PIEGfxTarget targets[kPIEGfxExtendedTargetCount];
} PIEGfxInfoExtended;

enum {
	kPIEGfxAdrenoSpaceDriver = 0,
	kPIEGfxAdrenoSpaceClient = 1,
	kPIEGfxAdrenoSpaceGMU = 2,
	kPIEGfxAdrenoSpaceCount = 3,

	kPIEGfxAdrenoZapNone = 0,
	kPIEGfxAdrenoZapActive = 1,
	kPIEGfxAdrenoZapFailed = 2,

	kPIEGfxAdrenoFaultGPU = 0,
	kPIEGfxAdrenoFaultGMU = 1,
	kPIEGfxAdrenoFaultUnknown = 2,
};
typedef struct PIEGfxAdrenoState {
	uint32_t version, size;
	uint32_t power;
	uint32_t zap;
	int32_t zapResult;
	uint32_t powerStep;
	uint32_t faultCount;
	uint32_t faultSource;
	uint32_t faultStatus;
	uint32_t faultSyndrome;
	uint32_t faultStream;
	uint32_t reserved;
	uint64_t faultAddress;
	uint64_t faultTable;
} PIEGfxAdrenoState;

#define kPIEGfxDE33Version 1U
enum {
    kPIEGfxDE33PlanePrimary = 0,
    kPIEGfxDE33PlaneOverlay = 1,
    kPIEGfxDE33PlaneHUD = 2,
    kPIEGfxDE33PlaneCount = 3,
    kPIEGfxDE33PlaneEnabled = 1U << 0,
    kPIEGfxDE33PlanHUDOnly = 1U << 0,
    kPIEGfxDE33Width = 640,
    kPIEGfxDE33Height = 480,
    kPIEGfxDE33HUDWidth = 96,
    kPIEGfxDE33HUDHeight = 20,
    kPIEGfxDE33MaxPitch = 65532,
    kPIEGfxDE33FrameNanoseconds = 16747500,
    kPIEGfxDE33PixelClockHz = 24000000,
    kPIEGfxDE33HFrontPorch = 84,
    kPIEGfxDE33HSync = 20,
    kPIEGfxDE33HBackPorch = 26,
    kPIEGfxDE33VFrontPorch = 27,
    kPIEGfxDE33VSync = 4,
    kPIEGfxDE33VBackPorch = 11,
};

/*
 * Native DE33 runs only in this one boot mode. Any other mode keeps Copy.
 */
static inline int
PIEGfxDE33BootModeQualified(const PIEGfxBootMode *mode)
{
	const PIEGfxDisplayAxis *h = &mode->horizontal, *v = &mode->vertical;
	return mode->pixelClockHz == kPIEGfxDE33PixelClockHz && mode->width == kPIEGfxDE33Width &&
	    mode->height == kPIEGfxDE33Height && mode->stride == kPIEGfxDE33Width * 4U &&
	    mode->format == kPIEGfxConsoleXRGB8888 && mode->port == 0 && mode->connector == kPIEGfxBootConnectorRGB &&
	    h->active == kPIEGfxDE33Width && h->frontPorch == kPIEGfxDE33HFrontPorch && h->sync == kPIEGfxDE33HSync &&
	    h->backPorch == kPIEGfxDE33HBackPorch && v->active == kPIEGfxDE33Height &&
	    v->frontPorch == kPIEGfxDE33VFrontPorch && v->sync == kPIEGfxDE33VSync &&
	    v->backPorch == kPIEGfxDE33VBackPorch && mode->hsyncPolarity == kPIEGfxBootSyncPositive &&
	    mode->vsyncPolarity == kPIEGfxBootSyncPositive;
}
#define kPIEGfxDE33FormatXRGB8888 0x34325258U
#define kPIEGfxDE33FormatARGB8888 0x34325241U
typedef struct PIEGfxDE33Plane {
    uint32_t flags, handle;
    uint64_t offset;
    uint32_t pitch, format;
    uint32_t width, height;
    uint32_t x, y;
} PIEGfxDE33Plane;
typedef struct PIEGfxDE33Plan {
    uint32_t version, size;
    uint64_t token;
    uint64_t generation;
    uint64_t ownership;
    uint32_t flags, hudRevision;
    PIEGfxDE33Plane planes[kPIEGfxDE33PlaneCount];
} PIEGfxDE33Plan;
enum {
    kPIEGfxDE33StateOwned = 1U << 0,
    kPIEGfxDE33StateArmed = 1U << 1,
    kPIEGfxDE33StateFault = 1U << 2,
    kPIEGfxDE33StateObserverStalled = 1U << 3,
    kPIEGfxDE33StateRestored = 1U << 4,
};
typedef struct PIEGfxDE33State {
    uint32_t version, size;
    uint64_t generation, ownership;
    uint64_t armed, applied, retired;
    uint64_t frame, frameTime, appliedFrame;
    uint32_t hudArmed, hudApplied, hudRetired, flags;
    uint32_t underflows, missedWindows, retiring, spurious;
    uint64_t frameNanoseconds;
} PIEGfxDE33State;

#define kPIEGfxOVLVersion 1U
#define kPIEGfxOVLFormatXRGB8888 kPIEGfxDE33FormatXRGB8888
#define kPIEGfxOVLFormatARGB8888 kPIEGfxDE33FormatARGB8888
enum {
    kPIEGfxOVLPlanePrimary = 0,
    kPIEGfxOVLPlaneOverlay = 1,
    kPIEGfxOVLPlaneOverlay2 = 2,
    kPIEGfxOVLPlaneHUD = 3,
    kPIEGfxOVLPlaneCount = 4,
    kPIEGfxOVLPlaneEnabled = 1U << 0,
    kPIEGfxOVLPlanHUDOnly = 1U << 0,
    kPIEGfxOVLWidth = 1920,
    kPIEGfxOVLHeight = 1200,
    kPIEGfxOVLMaxPitch = 65532,
    kPIEGfxOVLPixelClockHz = 158500000,
    kPIEGfxOVLFrameNanoseconds = 16665741,
    kPIEGfxOVLHFrontPorch = 48,
    kPIEGfxOVLHSync = 32,
    kPIEGfxOVLHBackPorch = 120,
    kPIEGfxOVLVFrontPorch = 3,
    kPIEGfxOVLVSync = 6,
    kPIEGfxOVLVBackPorch = 37,
    kPIEGfxOVLStateOwned = kPIEGfxDE33StateOwned,
    kPIEGfxOVLStateArmed = kPIEGfxDE33StateArmed,
    kPIEGfxOVLStateFault = kPIEGfxDE33StateFault,
    kPIEGfxOVLStateObserverStalled = kPIEGfxDE33StateObserverStalled,
    kPIEGfxOVLStateRestored = kPIEGfxDE33StateRestored,
};
static inline int
PIEGfxOVLBootModeQualified(const PIEGfxBootMode *mode)
{
	const PIEGfxDisplayAxis *h = &mode->horizontal, *v = &mode->vertical;
	return mode->pixelClockHz == kPIEGfxOVLPixelClockHz && mode->width == kPIEGfxOVLWidth &&
	    mode->height == kPIEGfxOVLHeight && mode->stride == kPIEGfxOVLWidth * 4U &&
	    mode->format == kPIEGfxConsoleXRGB8888 && mode->port == 0 && mode->connector == kPIEGfxBootConnectorEDP &&
	    h->active == kPIEGfxOVLWidth && h->frontPorch == kPIEGfxOVLHFrontPorch && h->sync == kPIEGfxOVLHSync &&
	    h->backPorch == kPIEGfxOVLHBackPorch && v->active == kPIEGfxOVLHeight &&
	    v->frontPorch == kPIEGfxOVLVFrontPorch && v->sync == kPIEGfxOVLVSync && v->backPorch == kPIEGfxOVLVBackPorch;
}
typedef PIEGfxDE33Plane PIEGfxOVLPlane;
typedef PIEGfxDE33State PIEGfxOVLState;
typedef struct PIEGfxOVLPlan {
    uint32_t version, size;
    uint64_t token;
    uint64_t generation;
    uint64_t ownership;
    uint32_t flags, hudRevision;
    PIEGfxOVLPlane planes[kPIEGfxOVLPlaneCount];
} PIEGfxOVLPlan;
typedef struct {
    uint32_t version, size, clock, flags;
    uint64_t rateHz, minimumHz, maximumHz;
} PIEGfxClockInfo;
enum {
    kPIEGfxClockStateKnown = 1U << 0,
    kPIEGfxClockStateOn = 1U << 1,
};
typedef struct {
    uint32_t handle, operation;
    uint64_t offset, length;
} PIEGfxSyncBufferRequest;

typedef struct PIEGfxRegion {
	uint32_t version;
	uint32_t size;
	uint32_t index;
	uint32_t regIndex;
	uint64_t physicalBase;
	uint64_t length;
	uint64_t mappingOffset;
	uint64_t mappingLength;
	uint32_t flags;
	uint32_t roles;
	char nodePath[kPIEGfxPathSize];
	char compatible[kPIEGfxCompatibleSize];
} PIEGfxRegion;

typedef struct PIEGfxInterrupt {
	uint32_t version;
	uint32_t size;
	uint32_t index;
	uint32_t interruptIndex;
	uint32_t roles;
	uint32_t reserved;
	char nodePath[kPIEGfxPathSize];
} PIEGfxInterrupt;

enum {
	kPIEGfxEventGPUSuspend = 0xffff0001U,
	kPIEGfxEventGPUResume = 0xffff0002U,
	kPIEGfxEventDisplayResume = 0xffff0003U,
	kPIEGfxResumeReset = 1U << 0,
	kPIEGfxResumeLost = 1U << 1,
};

typedef struct PIEGfxEvent {
	uint32_t index;
	uint32_t reserved;
	uint64_t count;
	uint64_t timestamp;
} PIEGfxEvent;

typedef struct PIEGfxReadRegistersRequest {
	uint32_t region;
	uint32_t count;
	uint64_t offset;
} PIEGfxReadRegistersRequest;

typedef struct PIEGfxRegisterValues {
	uint32_t version;
	uint32_t size;
	uint32_t count;
	uint32_t reserved;
	uint32_t values[kPIEGfxMaxRegisterCount];
} PIEGfxRegisterValues;

typedef struct PIEGfxRegisterWrite {
	uint64_t offset;
	uint32_t value;
	uint32_t reserved;
} PIEGfxRegisterWrite;

typedef struct PIEGfxWriteRegistersRequest {
	uint32_t region;
	uint32_t count;
	PIEGfxRegisterWrite registers[kPIEGfxMaxRegisterCount];
} PIEGfxWriteRegistersRequest;

typedef struct PIEGfxRegisterMaskedWrite {
	uint64_t offset;
	uint32_t mask;
	uint32_t value;
} PIEGfxRegisterMaskedWrite;

typedef struct PIEGfxMaskedWriteRegistersRequest {
	uint32_t region;
	uint32_t count;
	PIEGfxRegisterMaskedWrite registers[kPIEGfxMaxRegisterCount];
} PIEGfxMaskedWriteRegistersRequest;

typedef struct PIEGfxAllocateBufferRequest {
	uint64_t length;
	uint32_t target;
	uint32_t flags;
} PIEGfxAllocateBufferRequest;

typedef struct PIEGfxImportSurfaceRequest {
	uint32_t identifier;
	uint32_t source;
	uint32_t target;
	uint32_t reserved;
} PIEGfxImportSurfaceRequest;

typedef struct PIEGfxMemoryInfo {
	uint32_t version;
	uint32_t size;
	uint32_t handle;
	uint32_t target;
	uint64_t length;
	uint64_t busAddress;
	uint32_t flags;
	uint32_t segmentCount;
	uint32_t cachePolicy;
	uint32_t reserved;
} PIEGfxMemoryInfo;

typedef struct PIEGfxReleaseMemoryBatchRequest {
	uint32_t count;
	uint32_t reserved;
	uint32_t handles[kPIEGfxMaxReleaseMemoryBatch];
} PIEGfxReleaseMemoryBatchRequest;

typedef struct PIEGfxReleaseMaliMemoryBatchRequest {
	uint32_t version;
	uint32_t size;
	uint32_t count;
	uint32_t reserved;
	uint32_t handles[kPIEGfxMaxReleaseMemoryBatch];
	uint32_t addressSpaces[kPIEGfxMaxReleaseMemoryBatch];
} PIEGfxReleaseMaliMemoryBatchRequest;

typedef struct PIEGfxReleaseMemoryBatchResults {
	uint32_t version;
	uint32_t size;
	uint32_t count;
	uint32_t reserved;
	int32_t results[kPIEGfxMaxReleaseMemoryBatch];
	uint8_t causes[kPIEGfxMaxReleaseMemoryBatch];
} PIEGfxReleaseMemoryBatchResults;

typedef struct PIEGfxGetSegmentsRequest {
	uint32_t handle;
	uint32_t first;
	uint32_t count;
	uint32_t reserved;
} PIEGfxGetSegmentsRequest;

typedef struct PIEGfxSegment {
	uint64_t busAddress;
	uint64_t length;
} PIEGfxSegment;

typedef struct PIEGfxSegments {
	uint32_t version;
	uint32_t size;
	uint32_t handle;
	uint32_t first;
	uint32_t count;
	uint32_t totalCount;
	PIEGfxSegment segments[kPIEGfxMaxSegmentsPerCall];
	uint64_t dmaAddressMask;
	uint32_t physicalAddressBits;
	uint32_t flags;
} PIEGfxSegments;

enum {
	kPIEGfxDMAReachVerified = 1U << 0,
	kPIEGfxDMAReachConservative = 1U << 1,
};

typedef struct PIEGfxConsoleModeRequest {
	uint32_t width;
	uint32_t height;
	uint32_t format;
	uint32_t reserved;
} PIEGfxConsoleModeRequest;

typedef struct PIEGfxConsoleMode {
	uint32_t version;
	uint32_t size;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	uint32_t format;
	PIEGfxMemoryInfo memory;
} PIEGfxConsoleMode;

typedef struct PIEGfxConsoleSnapshotInfo {
	uint32_t version;
	uint32_t size;
	uint32_t channelCount;
	uint32_t wordCount;
} PIEGfxConsoleSnapshotInfo;

#if defined(__cplusplus)
static_assert(sizeof(PIEGfxTarget) == 24, "PIEGfxTarget ABI");
static_assert(sizeof(PIEGfxSyncBufferRequest) == 24, "PIEGfxSyncBufferRequest ABI");
static_assert(sizeof(PIEGfxClockInfo) == 40, "PIEGfxClockInfo ABI");
static_assert(sizeof(PIEGfxBootMode) == 168, "PIEGfxBootMode ABI");
static_assert(sizeof(PIEGfxInfo) == 128, "PIEGfxInfo ABI");
static_assert(sizeof(PIEGfxInfoExtended) == 152, "PIEGfxInfoExtended ABI");
static_assert(sizeof(PIEGfxAdrenoState) == 64, "PIEGfxAdrenoState ABI");
static_assert(sizeof(PIEGfxDE33Plane) == 40, "PIEGfxDE33Plane ABI");
static_assert(sizeof(PIEGfxDE33Plan) == 160, "PIEGfxDE33Plan ABI");
static_assert(sizeof(PIEGfxDE33State) == 112, "PIEGfxDE33State ABI");
static_assert(sizeof(PIEGfxOVLPlan) == 200, "PIEGfxOVLPlan ABI");
static_assert(sizeof(PIEGfxRegion) == 440, "PIEGfxRegion ABI");
static_assert(sizeof(PIEGfxInterrupt) == 280, "PIEGfxInterrupt ABI");
static_assert(sizeof(PIEGfxEvent) == 24, "PIEGfxEvent ABI");
static_assert(sizeof(PIEGfxReadRegistersRequest) == 16, "PIEGfxReadRegistersRequest ABI");
static_assert(sizeof(PIEGfxRegisterValues) == 272, "PIEGfxRegisterValues ABI");
static_assert(sizeof(PIEGfxRegisterWrite) == 16, "PIEGfxRegisterWrite ABI");
static_assert(sizeof(PIEGfxWriteRegistersRequest) == 1032, "PIEGfxWriteRegistersRequest ABI");
static_assert(sizeof(PIEGfxRegisterMaskedWrite) == 16, "PIEGfxRegisterMaskedWrite ABI");
static_assert(sizeof(PIEGfxMaskedWriteRegistersRequest) == 1032, "PIEGfxMaskedWriteRegistersRequest ABI");
static_assert(sizeof(PIEGfxAllocateBufferRequest) == 16, "PIEGfxAllocateBufferRequest ABI");
static_assert(sizeof(PIEGfxImportSurfaceRequest) == 16, "PIEGfxImportSurfaceRequest ABI");
static_assert(sizeof(PIEGfxMemoryInfo) == 48, "PIEGfxMemoryInfo ABI");
static_assert(sizeof(PIEGfxReleaseMemoryBatchRequest) == 264, "PIEGfxReleaseMemoryBatchRequest ABI");
static_assert(sizeof(PIEGfxReleaseMaliMemoryBatchRequest) == 528, "PIEGfxReleaseMaliMemoryBatchRequest ABI");
static_assert(sizeof(PIEGfxReleaseMemoryBatchResults) == 336, "PIEGfxReleaseMemoryBatchResults ABI");
static_assert(sizeof(PIEGfxGetSegmentsRequest) == 16, "PIEGfxGetSegmentsRequest ABI");
static_assert(sizeof(PIEGfxSegment) == 16, "PIEGfxSegment ABI");
static_assert(sizeof(PIEGfxSegments) == 2088, "PIEGfxSegments ABI");
static_assert(sizeof(PIEGfxConsoleModeRequest) == 16, "PIEGfxConsoleModeRequest ABI");
static_assert(sizeof(PIEGfxConsoleMode) == 72, "PIEGfxConsoleMode ABI");
static_assert(sizeof(PIEGfxConsoleSnapshotInfo) == 16, "PIEGfxConsoleSnapshotInfo ABI");
static_assert((int)kPIEGfxMethodCount <= (int)kPIEGfxReservedMethodFirst, "PIEGfx reserved methods");
static_assert((int)kPIEGfxTargetLimit <= (int)kPIEGfxTargetDPU, "PIEGfx reserved targets");
static_assert(((uint32_t)kPIEGfxExtensionsKnown & (uint32_t)kPIEGfxExtensionsReserved) == 0, "PIEGfx reserved extensions");
#else
_Static_assert(sizeof(PIEGfxBootMode) == 168, "PIEGfxBootMode ABI");
_Static_assert(sizeof(PIEGfxInfo) == 128, "PIEGfxInfo ABI");
_Static_assert(sizeof(PIEGfxInfoExtended) == 152, "PIEGfxInfoExtended ABI");
_Static_assert(sizeof(PIEGfxAdrenoState) == 64, "PIEGfxAdrenoState ABI");
_Static_assert(sizeof(PIEGfxDE33Plane) == 40, "PIEGfxDE33Plane ABI");
_Static_assert(sizeof(PIEGfxDE33Plan) == 160, "PIEGfxDE33Plan ABI");
_Static_assert(sizeof(PIEGfxDE33State) == 112, "PIEGfxDE33State ABI");
_Static_assert(sizeof(PIEGfxOVLPlan) == 200, "PIEGfxOVLPlan ABI");
_Static_assert(sizeof(PIEGfxRegion) == 440, "PIEGfxRegion ABI");
_Static_assert(sizeof(PIEGfxInterrupt) == 280, "PIEGfxInterrupt ABI");
_Static_assert(sizeof(PIEGfxEvent) == 24, "PIEGfxEvent ABI");
_Static_assert(sizeof(PIEGfxReadRegistersRequest) == 16, "PIEGfxReadRegistersRequest ABI");
_Static_assert(sizeof(PIEGfxRegisterValues) == 272, "PIEGfxRegisterValues ABI");
_Static_assert(sizeof(PIEGfxRegisterWrite) == 16, "PIEGfxRegisterWrite ABI");
_Static_assert(sizeof(PIEGfxWriteRegistersRequest) == 1032, "PIEGfxWriteRegistersRequest ABI");
_Static_assert(sizeof(PIEGfxRegisterMaskedWrite) == 16, "PIEGfxRegisterMaskedWrite ABI");
_Static_assert(sizeof(PIEGfxMaskedWriteRegistersRequest) == 1032, "PIEGfxMaskedWriteRegistersRequest ABI");
_Static_assert(sizeof(PIEGfxAllocateBufferRequest) == 16, "PIEGfxAllocateBufferRequest ABI");
_Static_assert(sizeof(PIEGfxImportSurfaceRequest) == 16, "PIEGfxImportSurfaceRequest ABI");
_Static_assert(sizeof(PIEGfxMemoryInfo) == 48, "PIEGfxMemoryInfo ABI");
_Static_assert(sizeof(PIEGfxReleaseMemoryBatchRequest) == 264, "PIEGfxReleaseMemoryBatchRequest ABI");
_Static_assert(sizeof(PIEGfxReleaseMaliMemoryBatchRequest) == 528, "PIEGfxReleaseMaliMemoryBatchRequest ABI");
_Static_assert(sizeof(PIEGfxReleaseMemoryBatchResults) == 336, "PIEGfxReleaseMemoryBatchResults ABI");
_Static_assert(sizeof(PIEGfxGetSegmentsRequest) == 16, "PIEGfxGetSegmentsRequest ABI");
_Static_assert(sizeof(PIEGfxSegment) == 16, "PIEGfxSegment ABI");
_Static_assert(sizeof(PIEGfxSegments) == 2088, "PIEGfxSegments ABI");
_Static_assert(sizeof(PIEGfxConsoleModeRequest) == 16, "PIEGfxConsoleModeRequest ABI");
_Static_assert(sizeof(PIEGfxConsoleMode) == 72, "PIEGfxConsoleMode ABI");
_Static_assert(sizeof(PIEGfxConsoleSnapshotInfo) == 16, "PIEGfxConsoleSnapshotInfo ABI");
_Static_assert((int)kPIEGfxMethodCount <= (int)kPIEGfxReservedMethodFirst, "PIEGfx reserved methods");
_Static_assert((int)kPIEGfxTargetLimit <= (int)kPIEGfxTargetDPU, "PIEGfx reserved targets");
_Static_assert(((uint32_t)kPIEGfxExtensionsKnown & (uint32_t)kPIEGfxExtensionsReserved) == 0, "PIEGfx reserved extensions");
#endif

#endif

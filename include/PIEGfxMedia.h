/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */
#ifndef _PIEGFX_MEDIA_H_
#define _PIEGFX_MEDIA_H_

#include <stdint.h>

/* The video decoder of the RK3566.
 *
 * Usage: open PIEGfxController with type kPIEGfxMediaClient. Only
 * administrators may open it, one at a time. It is independent of the Display
 * and GPU connections: it has its own lock, event queue and handles. Open
 * returns Unsupported when the board has no decoder or the kernel does not
 * manage its power domain. An older PIEGfx returns BadArgument.
 *
 * Every structure starts with version and size. Set them to
 * kPIEGfxMediaVersion and sizeof before a call. Reserved fields are zero.
 *
 * Spaces. A space is one I/O address space of the decoder with its own page
 * tables. MediaCreateSpace returns its number, 1 to kPIEGfxMediaMaxSpaces.
 * MediaImportSurface maps an IOSurface of the calling task into a space.
 * MediaAllocateBuffer maps new memory into every space, at one address, also
 * into spaces that are created later. access tells whether the decoder may
 * write it. It is write-combined for the CPU. Map it with
 * IOConnectMapMemory64 and type kPIEGfxMediaBufferBase + handle.
 * An address is a multiple of 4096. Unmapped pages lie before and after it.
 * MediaRelease unmaps a handle and frees its memory. It returns Busy while the
 * decoder runs with that memory in reach. MediaDestroySpace needs a space
 * without surfaces and returns Busy while the decoder runs in it.
 *
 * Running. MediaActivate gives the decoder a space, and power and clock when
 * they are off. It returns Busy while the decoder runs. Then write the
 * registers. The write that sets bit 0 at startOffset starts the decoder. The
 * kernel extension clears the interrupts of the picture before first. The write
 * returns Busy, and starts nothing, when one stays or a picture runs.
 * Registers are read and written by call only, at offsets from the decoder's
 * window. A call takes up to kPIEGfxMediaMaxRegisters. The last kPIEGfxMediaMMUBytes
 * of the readable window are the MMU's registers and are never writable.
 *
 * Events come through the shared queue of memory type 0. Events that find it
 * full come later. Decoder and Fault events carry the number of the picture:
 * how often the start bit was set since the kernel extension started. GetInfo
 * tells it as pictures. A Decoder event comes only for the picture that runs,
 * and only when the decoder's interrupt register says so. Read that register,
 * clear it, then call MediaAckInterrupt. The line stays masked until then. Ack
 * turns the start bit off and proves the decoder idle. It returns Busy when the
 * decoder does not become idle, when no Decoder event came for the picture, and
 * when the event was the decoder's own timeout. Call MediaStop then. A Fault
 * event tells the address of a page fault, its flags kPIEGfxMediaFaultWrite.
 * The decoder waits then until MediaStop.
 *
 * MediaStop stops the decoder in any state. The kernel makes its bus idle and
 * turns its power off. Until then the clocks and page tables stay as they are.
 * Success proves that no access is left. MediaPowerOff turns an idle decoder
 * off. Failure of either means that the decoder could not be proved idle, for
 * example because another client holds the power domain. It is then off limits
 * until a restart: all calls but the information return NotResponding, and the
 * memory in its reach stays pinned.
 *
 * Suspend. Before a system suspend the kernel waits up to
 * kPIEGfxMediaSuspendMS for a running decoder and then stops it. A Suspend
 * event tells it, with kPIEGfxMediaSuspendLost in flags when it cut a picture
 * off. MediaActivate returns Busy until the Resume event. The decoder has lost
 * its registers then.
 *
 * Close and death of the client stop the decoder and release everything.
 */
#define kPIEGfxMediaClient          4U
#define kPIEGfxMediaVersion         1U
#define kPIEGfxMediaMaxSpaces       8U
#define kPIEGfxMediaMaxObjects      1024U
#define kPIEGfxMediaMaxRegisters    64U
#define kPIEGfxMediaMaxBytes        (512ULL << 20)
#define kPIEGfxMediaMMUBytes        0x40U
#define kPIEGfxMediaSuspendMS       200U
#define kPIEGfxMediaEventQueue      0U
#define kPIEGfxMediaBufferBase      0x10000U
#define kPIEGfxMediaQueueEntries    64U

enum {
	kPIEGfxMediaVDPU121 = 1,
};

enum {
	kPIEGfxMediaGetInfo = 0,
	kPIEGfxMediaReadRegisters = 1,
	kPIEGfxMediaWriteRegisters = 2,
	kPIEGfxMediaCreateSpace = 3,
	kPIEGfxMediaDestroySpace = 4,
	kPIEGfxMediaImportSurface = 5,
	kPIEGfxMediaAllocateBuffer = 6,
	kPIEGfxMediaRelease = 7,
	kPIEGfxMediaSync = 8,
	kPIEGfxMediaActivate = 9,
	kPIEGfxMediaAckInterrupt = 10,
	kPIEGfxMediaStop = 11,
	kPIEGfxMediaPowerOn = 12,
	kPIEGfxMediaPowerOff = 13,
	kPIEGfxMediaMethodCount = 14,
};

enum {
	kPIEGfxMediaPowered = 1U << 0,
	kPIEGfxMediaRunning = 1U << 1,
	kPIEGfxMediaDead = 1U << 2,
	kPIEGfxMediaSuspended = 1U << 3,
};

/* windowBase and windowLength tell the readable registers, nodeBase, nodeLength
 * and nodePath the decoder's node in the device tree. */
typedef struct {
	uint32_t version, size;
	uint32_t decoder, flags;
	uint64_t windowBase;
	uint32_t windowLength, startOffset;
	uint64_t nodeBase, nodeLength;
	uint32_t activeSpace, spaces, objects, stops;
	uint32_t pictures, reserved;
	uint64_t bytes, clockHz;
	char nodePath[256];
} PIEGfxMediaInfo;

typedef struct {
	uint32_t version, size;
	uint32_t offset, count;
	uint32_t values[kPIEGfxMediaMaxRegisters];
} PIEGfxMediaRead;

typedef struct {
	uint32_t version, size;
	uint32_t count, reserved;
	struct { uint32_t offset, value; } registers[kPIEGfxMediaMaxRegisters];
} PIEGfxMediaWrite;

/* port is an IOSurface port in the calling task. Input: space, port, access.
 * Output: handle, address, length. MediaAllocateBuffer takes length and
 * access and leaves space and port zero. */
enum {
	kPIEGfxMediaReadOnly = 0,
	kPIEGfxMediaReadWrite = 1,
};
typedef struct {
	uint32_t version, size;
	uint32_t space, port;
	uint32_t access, handle;
	uint32_t address, reserved;
	uint64_t length;
} PIEGfxMediaMemory;

/* MediaSync writes the CPU's data in a range back to memory and drops it from
 * the caches. Call it before the decoder reads or writes a surface, and before
 * the CPU reads a surface that the decoder wrote. For write-combined and
 * uncached surfaces it only orders the accesses. */
typedef struct {
	uint32_t version, size;
	uint32_t handle, reserved;
	uint64_t offset, length;
} PIEGfxMediaSyncRange;

enum {
	kPIEGfxMediaEventDecoder = 1,
	kPIEGfxMediaEventFault = 2,
	kPIEGfxMediaEventSuspend = 3,
	kPIEGfxMediaEventResume = 4,
	kPIEGfxMediaFaultWrite = 1U << 0,
	kPIEGfxMediaSuspendLost = 1U << 0,
};
typedef struct {
	uint32_t kind, flags;
	uint32_t space, address;
	uint32_t picture, count;
	uint64_t timestamp;
} PIEGfxMediaEvent;

#endif

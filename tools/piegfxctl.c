/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 The Blueberry Pie OS Authors */
#include <IOKit/IOKitLib.h>
#include <IOKit/IODataQueueClient.h>
#include <mach/mach.h>
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "PIEGfx.h"
#include "PIEBootFramebuffer.h"
#include "PIEGfxMedia.h"

static int report(const char *operation, kern_return_t result)
{
    if (result == KERN_SUCCESS) return 0;
    fprintf(stderr, "%s: 0x%x\n", operation, result);
    return 1;
}
static int closeConnection(io_connect_t connection, uint32_t role)
{
    int status = 0;
    if (role == kPIEGfxDisplayClient) {
        status = report("ReleaseDisplay", IOConnectCallScalarMethod(connection,
            kPIEGfxReleaseDisplay, NULL, 0, NULL, NULL));
    }
    if (report("close", IOServiceClose(connection))) status = 1;
    return status;
}
static bool number(const char *text, uint64_t *value)
{
    if (!text || *text < '0' || *text > '9') return false;
    char *end;
    errno = 0;
    *value = strtoull(text, &end, 0);
    return !errno && !*end;
}
static bool device(const char *text, uint64_t *value)
{
    const char *names[] = { "v3d", "mali", "hvs", "vop2" };
    for (unsigned i = 0; i < kPIEGfxTargetCount; i++) if (!strcmp(text, names[i])) { *value = i; return true; }
    return number(text, value) && *value < kPIEGfxTargetCount;
}
static kern_return_t info(io_connect_t connection, PIEGfxInfo *out)
{
    size_t size = sizeof(*out);
    kern_return_t result = IOConnectCallStructMethod(connection, kPIEGfxGetInfo, NULL, 0, out, &size);
    if (!result && (size != sizeof(*out) || out->size != size || out->version != kPIEGfxABIVersion ||
        out->targetCount > kPIEGfxTargetCount)) return kIOReturnBadMessageID;
    return result;
}
static kern_return_t region(io_connect_t connection, uint64_t index, PIEGfxRegion *out)
{
    size_t size = sizeof(*out);
    return IOConnectCallMethod(connection, kPIEGfxGetRegion, &index, 1, NULL, 0, NULL, NULL, out, &size);
}
static int inventory(io_connect_t connection)
{
    PIEGfxInfo value;
    kern_return_t result = info(connection, &value);
    if (result) return report("GetInfo", result);
    printf("ABI %u SoC %u regions %u interrupts %u conditions %#x\n", value.version, value.soc,
        value.regionCount, value.interruptCount, value.conditions);
    for (uint32_t i = 0; i < value.targetCount; i++) {
        const PIEGfxTarget *target = &value.targets[i];
        printf("target %u roles %#x DMA %#" PRIx64 " coherency %u flags %#x\n",
            target->device, target->roles, target->dmaAddressMask, target->coherency, target->flags);
    }
    for (uint64_t i = 0; i < value.regionCount; i++) {
        PIEGfxRegion value;
        result = region(connection, i, &value);
        if (result) return report("GetRegion", result);
        printf("region %u reg %u %#" PRIx64 "+%#" PRIx64 " flags %#x %.127s %.255s\n",
            value.index, value.regIndex, value.physicalBase, value.length, value.flags, value.compatible, value.nodePath);
    }
    for (uint64_t i = 0; i < value.interruptCount; i++) {
        PIEGfxInterrupt irq;
        size_t size = sizeof(irq);
        result = IOConnectCallMethod(connection, kPIEGfxGetInterrupt, &i, 1, NULL, 0, NULL, NULL, &irq, &size);
        if (result) return report("GetInterrupt", result);
        printf("interrupt %u line %u %.255s\n", irq.index, irq.interruptIndex, irq.nodePath);
    }
    return 0;
}
static int readRegisters(io_connect_t connection, uint64_t index, uint64_t offset, uint64_t count)
{
    if (index > UINT32_MAX || !count || count > kPIEGfxMaxRegisterCount) return 1;
    PIEGfxReadRegistersRequest request = { (uint32_t)index, (uint32_t)count, offset };
    PIEGfxRegisterValues values;
    size_t size = sizeof(values);
    kern_return_t result = IOConnectCallStructMethod(connection, kPIEGfxReadRegisters, &request, sizeof(request), &values, &size);
    if (result) return report("ReadRegisters", result);
    for (uint32_t i = 0; i < values.count; i++) printf("%#" PRIx64 ": %08x\n", offset + i * 4, values.values[i]);
    return 0;
}
static int peek(io_connect_t connection, const PIEGfxRegion *region, uint64_t offset)
{
    if (!(region->flags & kPIEGfxRegionMappable) || (offset & 3U) || region->length < 4 ||
        offset > region->length - 4 || region->mappingOffset > UINT64_MAX - offset) return 1;
    mach_vm_address_t address = 0;
    mach_vm_size_t size = 0;
    uint32_t type = kPIEGfxRegionBase + region->index;
    kern_return_t result = IOConnectMapMemory64(connection, type, mach_task_self(), &address, &size, kIOMapAnywhere);
    if (result) return report("map registers", result);
    uint64_t location = region->mappingOffset + offset;
    int status = 0;
    if (size < 4 || location > size - 4 || location > UINTPTR_MAX - 4 || address > UINTPTR_MAX - location - 4) status = 1;
    else {
        __asm__ volatile("dsb sy" ::: "memory");
        uint32_t value = *(volatile uint32_t *)(uintptr_t)(address + location);
        __asm__ volatile("dsb sy" ::: "memory");
        printf("%#" PRIx64 ": %08x\n", offset, value);
    }
    if (report("unmap registers", IOConnectUnmapMemory64(connection, type, mach_task_self(), address))) status = 1;
    return status;
}
static int allocation(io_connect_t connection, uint64_t length, uint32_t target, uint32_t flags)
{
    PIEGfxAllocateBufferRequest request = { length, target, flags };
    PIEGfxMemoryInfo memory;
    size_t size = sizeof(memory);
    kern_return_t result = IOConnectCallStructMethod(connection, kPIEGfxAllocateBuffer, &request, sizeof(request), &memory, &size);
    if (result) return report("AllocateBuffer", result);
    printf("handle %u bytes %" PRIu64 " segments %u effective-cache %u\n", memory.handle, memory.length,
        memory.segmentCount, memory.cachePolicy);
    mach_vm_address_t address = 0;
    mach_vm_size_t mapped = 0;
    uint32_t type = kPIEGfxBufferBase + memory.handle;
    result = IOConnectMapMemory64(connection, type, mach_task_self(), &address, &mapped, kIOMapAnywhere);
    int status = report("map buffer", result);
    if (!result) {
        if (mapped < memory.length) status = 1;
        else {
            unsigned char *bytes = (unsigned char *)(uintptr_t)address;
            for (uint64_t i = 0; i < memory.length; i++) if (bytes[i]) { status = 1; break; }
            if (!status) bytes[0] = 0x5a;
            PIEGfxSyncBufferRequest sync = { memory.handle, kPIEGfxSyncClean, 0, memory.length };
            if (report("SyncBuffer clean", IOConnectCallStructMethod(connection, kPIEGfxSyncBuffer, &sync, sizeof(sync), NULL, NULL))) status = 1;
            sync.operation = kPIEGfxSyncInvalidate;
            if (report("SyncBuffer invalidate", IOConnectCallStructMethod(connection, kPIEGfxSyncBuffer, &sync, sizeof(sync), NULL, NULL))) status = 1;
        }
        if (report("unmap buffer", IOConnectUnmapMemory64(connection, type, mach_task_self(), address))) status = 1;
    }
    uint64_t handle = memory.handle;
    if (report("FreeBuffer", IOConnectCallScalarMethod(connection, kPIEGfxFreeBuffer, &handle, 1, NULL, NULL))) status = 1;
    return status;
}
static int imported(io_connect_t connection, uint32_t identifier, uint32_t target)
{
    PIEGfxImportSurfaceRequest request = { identifier, kPIEGfxSurfaceID, target, 0 };
    PIEGfxMemoryInfo memory;
    size_t size = sizeof(memory);
    kern_return_t result = IOConnectCallStructMethod(connection, kPIEGfxImportSurface, &request, sizeof(request), &memory, &size);
    if (result) return report("ImportSurface", result);
    printf("handle %u bytes %" PRIu64 " segments %u cache %u\n", memory.handle, memory.length, memory.segmentCount, memory.cachePolicy);
    for (uint32_t first = 0; first < memory.segmentCount;) {
        PIEGfxGetSegmentsRequest query = { memory.handle, first, kPIEGfxMaxSegmentsPerCall, 0 };
        PIEGfxSegments segments;
        size = sizeof(segments);
        result = IOConnectCallStructMethod(connection, kPIEGfxGetSegments, &query, sizeof(query), &segments, &size);
        if (result) return report("GetSegments", result);
        if (!segments.count || segments.count > kPIEGfxMaxSegmentsPerCall) return 1;
        for (uint32_t i = 0; i < segments.count; i++) printf("%#" PRIx64 "+%#" PRIx64 "\n", segments.segments[i].busAddress, segments.segments[i].length);
        first += segments.count;
    }
    uint64_t handle = memory.handle;
    return report("ReleaseSurface", IOConnectCallScalarMethod(connection, kPIEGfxReleaseSurface, &handle, 1, NULL, NULL));
}
static int waitEvents(io_connect_t connection, uint64_t irq, uint64_t seconds)
{
    if (!seconds || seconds > 3600) return 1;
    mach_port_t port = IODataQueueAllocateNotificationPort();
    if (port == MACH_PORT_NULL) return 1;
    mach_vm_address_t address = 0;
    mach_vm_size_t size = 0;
    bool mapped = false, registered = false, enabled = false;
    kern_return_t result = IOConnectMapMemory64(connection, kPIEGfxEventQueue, mach_task_self(), &address, &size, kIOMapAnywhere);
    int status = report("map queue", result);
    if (!status) {
        mapped = true;
        result = IOConnectSetNotificationPort(connection, kPIEGfxEventQueue, port, 0);
        status = report("notification", result);
        registered = !status;
    }
    if (!status) {
        result = IOConnectCallScalarMethod(connection, kPIEGfxEnableInterrupt, &irq, 1, NULL, NULL);
        status = report("EnableInterrupt", result);
        enabled = !status;
    }
    time_t end = time(NULL) + (time_t)seconds;
    while (!status && time(NULL) < end) {
        struct { mach_msg_header_t header; unsigned char body[256]; } message;
        result = mach_msg(&message.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(message), port, 100, MACH_PORT_NULL);
        if (result != KERN_SUCCESS && result != MACH_RCV_TIMED_OUT) { status = report("wait notification", result); break; }
        IODataQueueMemory *queue = (IODataQueueMemory *)(uintptr_t)address;
        while (IODataQueueDataAvailable(queue)) {
            PIEGfxEvent event;
            uint32_t count = sizeof(event);
            result = IODataQueueDequeue(queue, &event, &count);
            if (result || count != sizeof(event)) { status = 1; break; }
            printf("interrupt %u count %" PRIu64 " time %" PRIu64 "\n", event.index, event.count, event.timestamp);
            uint64_t index = event.index;
            if (report("AckInterrupt", IOConnectCallScalarMethod(connection, kPIEGfxAckInterrupt, &index, 1, NULL, NULL))) { status = 1; break; }
        }
    }
    if (enabled) IOConnectCallScalarMethod(connection, kPIEGfxDisableInterrupt, &irq, 1, NULL, NULL);
    if (registered) IOConnectSetNotificationPort(connection, kPIEGfxEventQueue, MACH_PORT_NULL, 0);
    if (mapped) IOConnectUnmapMemory64(connection, kPIEGfxEventQueue, mach_task_self(), address);
    mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_RECEIVE, -1);
    return status;
}
static int clockCommand(io_connect_t connection, uint64_t clock, const char *operation, uint64_t rate)
{
    if (!strcmp(operation, "on") || !strcmp(operation, "off")) {
        uint64_t input[] = { clock, !strcmp(operation, "on") ? kPIEGfxOn : kPIEGfxOff };
        uint64_t state = kPIEGfxUnknown;
        uint32_t count = 1;
        kern_return_t result = IOConnectCallScalarMethod(connection, kPIEGfxClockSetState, input, 2, &state, &count);
        if (!result && (count != 1 || state > kPIEGfxOn)) result = kIOReturnBadMessageID;
        int status = report("ClockSetState", result);
        if (!status) printf("state %s\n", state == kPIEGfxOn ? "on" : "off");
        return status;
    }
    uint64_t input[] = { clock, rate };
    PIEGfxClockInfo value;
    size_t size = sizeof(value);
    bool set = !strcmp(operation, "set");
    kern_return_t result = IOConnectCallMethod(connection, set ? kPIEGfxClockSet :
        !strcmp(operation, "range") ? kPIEGfxClockRange : kPIEGfxClockGet,
        input, set ? 2 : 1, NULL, 0, NULL, NULL, set ? NULL : &value, set ? NULL : &size);
    if (!result && !set && size != sizeof(value)) result = kIOReturnBadMessageID;
    int status = report("Clock", result);
    if (!status && !set) {
        const char *state = !(value.flags & kPIEGfxClockStateKnown) ? "unknown" :
            (value.flags & kPIEGfxClockStateOn) ? "on" : "off";
        if (!strcmp(operation, "state")) printf("state %s\n", state);
        else printf("rate %" PRIu64 " min %" PRIu64 " max %" PRIu64 " flags %#x state %s\n",
            value.rateHz, value.minimumHz, value.maximumHz, value.flags, state);
    }
    return status;
}
static const char *adrenoStep(uint32_t step)
{
    static const char *const names[] = { "done", "bus clocks", "CX power on", "GMU clock rate", "GMU clocks",
        "SMMU layout", "SMMU streams", "SMMU sync", "GX power off", "CX power off", "kept off" };
    return step < sizeof(names) / sizeof(names[0]) ? names[step] : "unknown";
}
static int adrenoState(io_connect_t connection, PIEGfxAdrenoState *state)
{
    size_t size = sizeof(*state);
    kern_return_t result = IOConnectCallStructMethod(connection, kPIEGfxAdrenoGetState, NULL, 0, state, &size);
    if (!result && (size != sizeof(*state) || state->size != size || state->version != kPIEGfxABIVersion)) result = kIOReturnBadMessageID;
    return report("AdrenoGetState", result);
}
static void adrenoPrint(const PIEGfxAdrenoState *state)
{
    printf("power %s step %s zap %s result %d faults %u\n", state->power == kPIEGfxOn ? "on" :
        state->power == kPIEGfxOff ? "off" : "unknown", adrenoStep(state->powerStep),
        state->zap == kPIEGfxAdrenoZapActive ? "active" : state->zap == kPIEGfxAdrenoZapNone ? "none" : "refused",
        state->zapResult, state->faultCount);
    if (state->faultCount) printf("last fault source %u status %#x syndrome %#x stream %#x address %#" PRIx64 " table %#" PRIx64 "\n",
        state->faultSource, state->faultStatus, state->faultSyndrome, state->faultStream, state->faultAddress, state->faultTable);
}
static int adrenoSwitch(io_connect_t connection, bool on, uint32_t faults, double *milliseconds)
{
    uint64_t input[] = { kPIEGfxTargetAdreno, on ? kPIEGfxPowerOn : kPIEGfxPowerOff };
    PIEGfxAdrenoState state;
    uint64_t start = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
    int status = report(on ? "GPUPower on" : "GPUPower off", IOConnectCallScalarMethod(connection, kPIEGfxGPUPower, input, 2, NULL, NULL));
    *milliseconds = (double)(clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - start) / 1e6;
    if (adrenoState(connection, &state)) return 1;
    if (!status && state.power == (on ? kPIEGfxOn : kPIEGfxOff) && !state.powerStep && state.faultCount == faults) return 0;
    fprintf(stderr, "expected power %s step done faults %u\n", on ? "on" : "off", faults);
    adrenoPrint(&state);
    return 1;
}
static int adrenoCommand(io_connect_t connection, uint64_t cycles)
{
    uint64_t wanted = kPIEGfxExtensionAdreno, granted = 0;
    uint32_t count = 1;
    PIEGfxAdrenoState state;
    if (report("NegotiateExtensions", IOConnectCallScalarMethod(connection, kPIEGfxNegotiateExtensions, &wanted, 1, &granted, &count))) return 1;
    if (count != 1 || granted != wanted) { fprintf(stderr, "Adreno unavailable\n"); return 1; }
    if (adrenoState(connection, &state)) return 1;
    adrenoPrint(&state);
    if (!cycles) return 0;
    if (state.power != kPIEGfxOff) { fprintf(stderr, "the power must be off first\n"); return 1; }
    double slowest[2] = { 0, 0 };
    uint32_t faults = state.faultCount;
    for (uint64_t cycle = 1; cycle <= cycles; cycle++) {
        for (int on = 1; on >= 0; on--) {
            double time;
            if (adrenoSwitch(connection, on, faults, &time)) { fprintf(stderr, "stopped in cycle %" PRIu64 "\n", cycle); return 1; }
            if (time > slowest[on]) slowest[on] = time;
        }
    }
    printf("%" PRIu64 " power cycles, slowest on %.2f ms off %.2f ms\n", cycles, slowest[1], slowest[0]);
    return 0;
}
static void usage(const char *name)
{
    fprintf(stderr, "usage: %s [info | boot | copy-info | regs REGION OFFSET COUNT | peek REGION OFFSET | wait IRQ SECONDS |\n"
        "  alloc BYTES v3d|mali|hvs|vop2 wc|cached [contig] | surface ID TARGET |\n"
        "  power v3d|mali on|off|reset|state | clock ID get|range|state|on|off|set [HZ] |\n"
        "  console WIDTH HEIGHT rgb565|xrgb8888 | graphics 0|1 | shown | hidden | display-done |\n"
        "  adreno state | adreno power [CYCLES] |\n"
        "  media info | media read [OFFSET COUNT] | media space]\n"
        "wait needs an enabled hardware interrupt cause. Serialize all operations with the display or GPU owner.\n", name);
}
static int mediaCall(io_connect_t connection, const char *name, uint32_t selector, const uint64_t *input)
{
    return report(name, IOConnectCallScalarMethod(connection, selector, input, input ? 1 : 0, NULL, NULL));
}
static int mediaInfo(io_connect_t connection)
{
    PIEGfxMediaInfo info;
    size_t size = sizeof(info);
    kern_return_t result = IOConnectCallStructMethod(connection, kPIEGfxMediaGetInfo, NULL, 0, &info, &size);
    if (result) return report("MediaGetInfo", result);
    printf("decoder %u window %#" PRIx64 "+%#x start %#x clock %" PRIu64 " flags %#x space %u of %u objects %u bytes %" PRIu64
        " stops %u %.255s\n", info.decoder, info.windowBase, info.windowLength, info.startOffset, info.clockHz, info.flags,
        info.activeSpace, info.spaces, info.objects, info.bytes, info.stops, info.nodePath);
    return 0;
}
static int mediaRead(io_connect_t connection, uint32_t offset, uint32_t count)
{
    for (uint32_t done = 0; done < count;) {
        uint32_t part = count - done < 32 ? count - done : 32;
        PIEGfxMediaRead request = { kPIEGfxMediaVersion, sizeof(request), offset + done * 4, part, { 0 } };
        size_t size = sizeof(request);
        kern_return_t result = IOConnectCallStructMethod(connection, kPIEGfxMediaReadRegisters, &request, sizeof(request), &request, &size);
        if (result) return report("MediaReadRegisters", result);
        for (uint32_t i = 0; i < part; i++)
            printf("%s%03x: %08x%s", i % 4 ? "  " : "", request.offset + i * 4, request.values[i], i % 4 == 3 || i + 1 == part ? "\n" : "");
        done += part;
    }
    return 0;
}
/* read turns the decoder's power on and only reads its registers. space also
 * gives the decoder an empty address space and shows the MMU's registers. */
static int media(io_service_t service, int argc, char **argv)
{
    uint64_t offset = 0, count = 272;
    bool read = argc >= 1 && !strcmp(argv[0], "read") && (argc == 1 || (argc == 3 && number(argv[1], &offset) && number(argv[2], &count)));
    bool space = argc == 1 && !strcmp(argv[0], "space"), query = argc == 1 && !strcmp(argv[0], "info");
    if ((!read && !space && !query) || offset > UINT32_MAX || count > 272) return 2;
    io_connect_t connection = IO_OBJECT_NULL;
    if (report("open media", IOServiceOpen(service, mach_task_self(), kPIEGfxMediaClient, &connection))) return 1;
    int status = mediaInfo(connection);
    if (!status && read) {
        status = mediaCall(connection, "MediaPowerOn", kPIEGfxMediaPowerOn, NULL);
        if (!status) status = mediaRead(connection, (uint32_t)offset, (uint32_t)count);
    } else if (!status && space) {
        uint64_t number = 0;
        uint32_t outputs = 1;
        status = report("MediaCreateSpace", IOConnectCallScalarMethod(connection, kPIEGfxMediaCreateSpace, NULL, 0, &number, &outputs));
        if (!status) status = mediaCall(connection, "MediaActivate", kPIEGfxMediaActivate, &number);
        if (!status) status = mediaRead(connection, 0x400, 12);
        if (!status) status = mediaInfo(connection);
    }
    if (!query && mediaCall(connection, "MediaPowerOff", kPIEGfxMediaPowerOff, NULL)) status = 1;
    if (report("close", IOServiceClose(connection))) status = 1;
    return status;
}
int main(int argc, char **argv)
{
    const char *command = argc > 1 ? argv[1] : "info";
    if (!strcmp(command, "copy-info") && argc == 2) {
        io_service_t copy = IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceMatching(kPIEBootFramebufferClass));
        if (!copy) return report("Copy service", kIOReturnNotFound);
        io_connect_t connection = IO_OBJECT_NULL;
        kern_return_t result = IOServiceOpen(copy, mach_task_self(), kPIEGfxCopyClient, &connection);
        if (!result) {
            PIEBootFramebufferInfo binding;
            size_t size = sizeof(binding);
            result = IOConnectCallStructMethod(connection, kPIEBootFramebufferRefresh, NULL, 0, &binding, &size);
            if (!result && size == sizeof(binding)) {
                printf("Copy generation %" PRIu64 " %ux%u stride %u format %#x\n", binding.generation,
                    binding.width, binding.height, binding.bytesPerRow, binding.pixelFormat);
            } else if (!result) result = kIOReturnBadMessageID;
            IOServiceClose(connection);
        }
        IOObjectRelease(copy);
        return report("Copy refresh", result);
    }
    if (!strcmp(command, "media")) {
        io_service_t service = IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceMatching(kPIEGfxControllerClass));
        if (!service) return report("PIEGfx service", kIOReturnNotFound);
        int status = media(service, argc - 2, argv + 2);
        IOObjectRelease(service);
        if (status == 2) usage(argv[0]);
        return status ? 1 : 0;
    }
    uint32_t role = kPIEGfxMetadataClient;
    uint64_t a = 0, b = 0, c = 0;
    bool registers = !strcmp(command, "regs") || !strcmp(command, "peek");
    bool wait = !strcmp(command, "wait"), alloc = !strcmp(command, "alloc"), surface = !strcmp(command, "surface");
    bool power = !strcmp(command, "power"), clock = !strcmp(command, "clock");
    bool console = !strcmp(command, "console"), graphics = !strcmp(command, "graphics");
    bool shown = !strcmp(command, "shown"), hidden = !strcmp(command, "hidden"), done = !strcmp(command, "display-done");
    bool boot = !strcmp(command, "boot"), list = !strcmp(command, "info");
    bool valid = (boot || list || shown || hidden || done) && argc <= 2;
    if (registers) valid = argc == (!strcmp(command, "regs") ? 5 : 4) && number(argv[2], &a) && number(argv[3], &b) && (argc == 4 || number(argv[4], &c));
    if (wait) valid = argc == 4 && number(argv[2], &a) && number(argv[3], &b);
    if (alloc || surface) valid = argc >= 4 && number(argv[2], &a) && device(argv[3], &b) && (surface ? argc == 4 :
        (argc == 5 || (argc == 6 && !strcmp(argv[5], "contig"))) && (!strcmp(argv[4], "wc") || !strcmp(argv[4], "cached")));
    if (power) valid = argc == 4 && device(argv[2], &a) && a < kPIEGfxTargetHVS &&
        (!strcmp(argv[3], "on") || !strcmp(argv[3], "off") || !strcmp(argv[3], "reset") || !strcmp(argv[3], "state"));
    if (clock) valid = argc >= 4 && number(argv[2], &a) && a < kPIEGfxClockCount &&
        ((argc == 4 && (!strcmp(argv[3], "get") || !strcmp(argv[3], "range") || !strcmp(argv[3], "state") ||
        !strcmp(argv[3], "on") || !strcmp(argv[3], "off"))) || (argc == 5 && !strcmp(argv[3], "set") && number(argv[4], &b)));
    if (console) valid = argc == 5 && number(argv[2], &a) && number(argv[3], &b) && a <= UINT32_MAX && b <= UINT32_MAX &&
        (!strcmp(argv[4], "rgb565") || !strcmp(argv[4], "xrgb8888"));
    bool adreno = !strcmp(command, "adreno");
    if (adreno) {
        valid = argc == 3 && !strcmp(argv[2], "state");
        if (argc >= 3 && !strcmp(argv[2], "power")) {
            a = 1;
            valid = argc == 3 || (argc == 4 && number(argv[3], &a) && a && a <= 100000);
        }
    }
    if (graphics) valid = argc == 3 && number(argv[2], &a) && a <= 1;
    if (!valid) { usage(argv[0]); return 1; }
    io_service_t service = IOServiceGetMatchingService(MACH_PORT_NULL, IOServiceMatching(kPIEGfxControllerClass));
    if (!service) { fprintf(stderr, "PIEGfx service not found\n"); return 1; }
    PIEGfxRegion chosenRegion = {0};
    io_connect_t connection = IO_OBJECT_NULL;
    kern_return_t result = IOServiceOpen(service, mach_task_self(), role, &connection);
    if (report("open metadata", result)) { IOObjectRelease(service); return 1; }
    if (registers || wait) {
        if (registers) {
            PIEGfxRegion value;
            result = region(connection, a, &value);
            if (!result) role = value.roles == (1U << kPIEGfxGPUClient) ? kPIEGfxGPUClient : kPIEGfxDisplayClient;
            if (!result) chosenRegion = value;
            a = !result ? value.index : a;
        } else {
            PIEGfxInterrupt value;
            size_t size = sizeof(value);
            result = IOConnectCallMethod(connection, kPIEGfxGetInterrupt, &a, 1, NULL, 0, NULL, NULL, &value, &size);
            if (!result) role = value.roles == (1U << kPIEGfxGPUClient) ? kPIEGfxGPUClient : kPIEGfxDisplayClient;
            a = !result ? value.index : a;
        }
    } else if (alloc || surface) role = b < kPIEGfxTargetHVS ? kPIEGfxGPUClient : kPIEGfxDisplayClient;
    else if (adreno || (power && strcmp(argv[3], "state"))) role = kPIEGfxGPUClient;
    else if (clock && (!strcmp(argv[3], "set") || !strcmp(argv[3], "on") || !strcmp(argv[3], "off")))
        role = a == kPIEGfxClockGPU ? kPIEGfxGPUClient : kPIEGfxDisplayClient;
    else if (console || graphics || shown || hidden || done) role = kPIEGfxDisplayClient;
    if (!result && role != kPIEGfxMetadataClient) {
        IOServiceClose(connection);
        connection = IO_OBJECT_NULL;
        result = IOServiceOpen(service, mach_task_self(), role, &connection);
    }
    IOObjectRelease(service);
    if (report("open role", result)) { if (connection) closeConnection(connection, role); return 1; }
    int status = 0;
    if (list) status = inventory(connection);
    else if (registers) status = argc == 4 ? peek(connection, &chosenRegion, b) : readRegisters(connection, a, b, c);
    else if (wait) status = waitEvents(connection, a, b);
    else if (alloc) status = allocation(connection, a, (uint32_t)b, (!strcmp(argv[4], "wc") ? kPIEGfxBufferWriteCombined : kPIEGfxBufferCached) | (argc == 6 ? kPIEGfxBufferContiguous : 0));
    else if (adreno) status = adrenoCommand(connection, a);
    else if (surface) status = a && a <= UINT32_MAX ? imported(connection, (uint32_t)a, (uint32_t)b) : 1;
    else if (power) {
        uint64_t input[] = { a, !strcmp(argv[3], "on") ? kPIEGfxPowerOn : !strcmp(argv[3], "off") ? kPIEGfxPowerOff : kPIEGfxPowerReset };
        uint64_t state = kPIEGfxUnknown;
        uint32_t count = 1;
        bool query = !strcmp(argv[3], "state");
        result = IOConnectCallScalarMethod(connection, query ? kPIEGfxGPUPowerState : kPIEGfxGPUPower, input, query ? 1 : 2, query ? &state : NULL, query ? &count : NULL);
        status = report(query ? "GPUPowerState" : "GPUPower", result);
        if (!status && query) printf("state %" PRIu64 "\n", state);
    } else if (clock) status = clockCommand(connection, a, argv[3], b);
    else if (boot) {
        PIEGfxBootMode mode;
        size_t size = sizeof(mode);
        status = report("GetBootMode", IOConnectCallStructMethod(connection, kPIEGfxGetBootMode, NULL, 0, &mode, &size));
        if (!status) {
            printf("%ux%u stride %u format %u pixel-clock %" PRIu64 " flags %#x generation %" PRIu64 "\n",
                mode.width, mode.height, mode.stride, mode.format, mode.pixelClockHz, mode.flags, mode.generation);
            if (mode.flags & kPIEGfxBootModeCheckedTiming) {
                printf("port %u connector %u panel %.63s H %u/%u/%u/%u V %u/%u/%u/%u polarity %u/%u\n",
                    mode.port, mode.connector, mode.panel[0] ? mode.panel : "unknown", mode.horizontal.active, mode.horizontal.frontPorch,
                    mode.horizontal.sync, mode.horizontal.backPorch, mode.vertical.active, mode.vertical.frontPorch,
                    mode.vertical.sync, mode.vertical.backPorch, mode.hsyncPolarity, mode.vsyncPolarity);
            }
        }
    } else if (console) {
        PIEGfxConsoleModeRequest request = { (uint32_t)a, (uint32_t)b, !strcmp(argv[4], "rgb565") ? kPIEGfxConsoleRGB565 : kPIEGfxConsoleXRGB8888, 0 };
        PIEGfxConsoleMode mode;
        size_t size = sizeof(mode);
        status = report("SetConsoleMode", IOConnectCallStructMethod(connection, kPIEGfxSetConsoleMode, &request, sizeof(request), &mode, &size));
        if (!status) printf("console handle %u stride %u\n", mode.memory.handle, mode.stride);
    } else if (shown) {
        PIEGfxConsoleSnapshotInfo snapshot;
        size_t size = sizeof(snapshot);
        status = report("ConsoleShown", IOConnectCallStructMethod(connection, kPIEGfxConsoleShown, NULL, 0, &snapshot, &size));
    } else status = report(command, IOConnectCallScalarMethod(connection, graphics ? kPIEGfxSetGraphics : hidden ? kPIEGfxConsoleHidden : kPIEGfxNotifyDisplayDone, graphics ? &a : NULL, graphics ? 1 : 0, NULL, NULL));
    if (closeConnection(connection, role)) status = 1;
    return status;
}

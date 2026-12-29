/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */
#ifndef _PIEGFX_MEDIA_PRIVATE_H_
#define _PIEGFX_MEDIA_PRIVATE_H_

#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOService.h>
#include <IOKit/IOSharedDataQueue.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOWorkLoop.h>

#include "PIEGfxMediaCore.h"
#include "PIEGfxRKTable.h"
#include "include/PIEGfxMedia.h"

class IOSurface;
class PIEGfxMedia;
class PIEGfxMemory;

enum {
	kPIEGfxMediaTableBytes = 65536,
	kPIEGfxMediaTableChunks = 512,
	kPIEGfxMediaWaitingEvents = 8,
	kPIEGfxMediaRetryMS = 10,
	kPIEGfxMediaMaxSpurious = 100,
};

struct PIEGfxMediaObject {
	PIEGfxMediaObject *next;
	uint32_t handle, space, address, access;
	uint64_t length;
	PIEGfxRKSegment *segments;
	uint32_t segmentCount;
	IOMemoryDescriptor *backing;
	IOSurface *surface;
	PIEGfxMemory *memory;
};

struct PIEGfxMediaSpace {
	bool used;
	PIEGfxRKTable table;
};

class PIEGfxMediaUserClient : public IOUserClient
{
	OSDeclareDefaultStructors(PIEGfxMediaUserClient);

public:
	bool initWith(PIEGfxMedia *media, task_t task, void *securityID, UInt32 type);
	virtual IOReturn clientClose(void) override;
	virtual IOReturn clientDied(void) override;
	virtual void free(void) override;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
	    IOExternalMethodDispatch *dispatch, OSObject *target, void *reference) override;
	virtual IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options, IOMemoryDescriptor **memory) override;
	virtual IOReturn registerNotificationPort(mach_port_t port, UInt32 type, io_user_reference_t reference) override;

private:
	PIEGfxMedia *fMedia;
	task_t fTask;
	IOSharedDataQueue *fQueue;
	PIEGfxMemory *fQueueMemory;
	mach_port_t fPort;
	bool fClosed;

	IOReturn close(void);
	void revoke(PIEGfxMemory *memory);

	friend class PIEGfxMedia;
};

/* The decoder. Every field below fLock is guarded by it. */
class PIEGfxMedia : public OSObject
{
	OSDeclareDefaultStructors(PIEGfxMedia);

public:
	static PIEGfxMedia *create(IOService *owner);
	virtual void free(void) override;
	void stop(void);
	IOReturn open(task_t task, void *securityID, UInt32 type, IOUserClient **handler);
	void suspend(void);
	void resume(void);

private:
	IOService *fOwner;
	IOService *fNode;
	IOService *fMMUNode;
	IOMemoryMap *fWindow;
	IOWorkLoop *fWorkLoop;
	IOFilterInterruptEventSource *fDecoderLine;
	IOFilterInterruptEventSource *fMMULine;
	IOTimerEventSource *fRetry;
	char fPath[256];

	IOLock *fLock;
	piemedia::Core *fCore;
	PIEGfxMediaUserClient *fClient;
	bool fStopping;
	bool fPending;
	bool fMMUPending;
	bool fLost;
	bool fStorm;
	uint32_t fEvents;
	uint32_t fSpurious;
	PIEGfxMediaEvent fWaiting[kPIEGfxMediaWaitingEvents];
	uint32_t fWaitingCount;
	uint32_t fActiveSpace;
	PIEGfxMediaSpace fSpaces[kPIEGfxMediaMaxSpaces];
	PIEGfxMediaObject *fObjects;
	uint32_t fObjectCount;
	uint32_t fNextHandle;
	uint64_t fBytes;
	IOBufferMemoryDescriptor *fTableChunks[kPIEGfxMediaTableChunks];
	uint32_t fTableChunkCount;
	uint32_t *fTableFree;

	bool initWith(IOService *owner);
	bool startInterrupts(void);
	void updateLines(void);
	void post(uint32_t kind, uint32_t flags, uint32_t space, uint32_t address);
	void forget(uint32_t index);
	void deliver(void);
	void stopped(void);
	uint32_t directory(uint32_t space) const;
	uint32_t *takeTable(uint32_t *address);
	void dropTable(PIEGfxRKTable *table);
	IOReturn describe(PIEGfxMediaObject *object);
	IOReturn publish(PIEGfxMediaObject *object);
	void unmap(PIEGfxMediaObject *object);
	void destroy(PIEGfxMediaObject *object);
	PIEGfxMediaObject *find(uint32_t handle) const;
	IOReturn createSpace(uint32_t *number);
	IOReturn destroySpace(uint32_t number);
	IOReturn import(PIEGfxMediaUserClient *client, PIEGfxMediaMemory *memory);
	IOReturn allocate(PIEGfxMediaUserClient *client, PIEGfxMediaMemory *memory);
	IOReturn releaseObject(PIEGfxMediaUserClient *client, uint32_t handle);
	IOReturn sync(const PIEGfxMediaSyncRange *range);
	void getInfo(PIEGfxMediaInfo *info) const;
	IOReturn readRegisters(PIEGfxMediaRead *request);
	IOReturn writeRegisters(const PIEGfxMediaWrite *request);
	IOReturn method(PIEGfxMediaUserClient *client, uint32_t selector, IOExternalMethodArguments *args);
	void close(PIEGfxMediaUserClient *client);

	static uint32_t coreRead(void *context, uint32_t offset);
	static void coreWrite(void *context, uint32_t offset, uint32_t value);
	static void coreDelay(void *context, uint32_t microseconds);
	static piemedia::Answer coreDomain(void *context, piemedia::Domain action);
	static int coreClock(void *context, uint32_t offset, uint32_t mask, uint32_t value);
	static uint32_t *tableAllocate(void *context, uint32_t *address);
	static void tablePublish(void *context, const uint32_t *entries, size_t bytes);
	static bool lineFilter(OSObject *owner, IOFilterInterruptEventSource *source);
	static void lineAction(OSObject *owner, IOInterruptEventSource *source, int count);
	static void retryAction(OSObject *owner, IOTimerEventSource *source);

	friend class PIEGfxMediaUserClient;
};

#endif

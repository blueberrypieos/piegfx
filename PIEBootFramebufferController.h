/* SPDX-License-Identifier: BSD-2-Clause */
/* Copyright (c) 2026 The Blueberry Pie OS Authors */
#ifndef PIE_BOOT_FRAMEBUFFER_CONTROLLER_H
#define PIE_BOOT_FRAMEBUFFER_CONTROLLER_H
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOCommandGate.h>
#include <pie/console.h>
#include <IOKit/IOSharedDataQueue.h>
#include "include/PIEBootFramebuffer.h"

class PIEGfxMemory;
class PIEBootFramebufferUserClient;
class PIEBootFramebufferController : public IOService {
    OSDeclareDefaultStructors(PIEBootFramebufferController);
    friend class PIEBootFramebufferUserClient;
    IOWorkLoop *fLoop;
    IOCommandGate *fGate;
    PIEBootFramebufferUserClient *fClient;
    pie_console_copy_claim_t *fClaim;
    PIEBootFramebufferInfo fInfo;
    bool fGateAdded, fStopping, fGraphics;
    IOReturn gated(IOReturn (^)(void));
    IOReturn closeClient(PIEBootFramebufferUserClient *);
    IOReturn dispatch(PIEBootFramebufferUserClient *, uint32_t, IOExternalMethodArguments *);
    IOReturn releaseClaim(void);
    IOReturn powerStatus(void);
    IOReturn refresh(void);
    IOReturn graphics(uint64_t generation, bool enabled);
    bool flushEvent(void);
    PIEBootFramebufferEvent fPendingEvent;
    bool fHaveEvent;
    bool fPowerHeld;
    uint64_t fSequence;
public:
    bool start(IOService *) override;
    void stop(IOService *) override;
    void free(void) override;
    IOWorkLoop *getWorkLoop(void) const override;
    IOReturn newUserClient(task_t, void *, UInt32, OSDictionary *, IOUserClient **) override;
};
class PIEBootFramebufferUserClient : public IOUserClient {
    OSDeclareDefaultStructors(PIEBootFramebufferUserClient);
    friend class PIEBootFramebufferController;
    PIEBootFramebufferController *fController;
    task_t fTask;
    bool fClosed;
    IOSharedDataQueue *fQueue;
    PIEGfxMemory *fQueueMemory;
    mach_port_t fPort;
    void cleanup(void);
public:
    bool initWith(PIEBootFramebufferController *, task_t, void *, UInt32);
    IOReturn clientClose(void) override;
    IOReturn clientDied(void) override;
    void free(void) override;
    IOReturn clientMemoryForType(UInt32, IOOptionBits *, IOMemoryDescriptor **) override;
    IOReturn registerNotificationPort(mach_port_t, UInt32, io_user_reference_t) override;
    IOReturn externalMethod(uint32_t, IOExternalMethodArguments *, IOExternalMethodDispatch *, OSObject *, void *) override;
};
#endif

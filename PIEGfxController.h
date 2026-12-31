/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#ifndef _PIEGFX_CONTROLLER_H_
#define _PIEGFX_CONTROLLER_H_

#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/IOSharedDataQueue.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOLocks.h>
#include <libkern/c++/OSArray.h>
#include <pexpert/pexpert.h>
#include <pie/console.h>
#include <pie/display.h>

#include "PIEGfxVOP2.h"
#include "include/PIEGfx.h"
#include "PIEGfxHVS.h"
#include "PIEGfxAccess.h"
#include "PIEGfxDE33.h"
#include "PIEGfxOVL.h"

enum {
	kPIEGfxMaxRegions = 128,
	kPIEGfxMaxInterrupts = 128,
	kPIEGfxRetainedRetryMinMS = 100,
	kPIEGfxRetainedRetryMaxMS = 5000,
	kPIEGfxRetainedCommitMS = 20,
	kPIEGfxRetainedDE33MS = 35,
	kPIEGfxOVLGuards = 6,
	kPIEGfxDE33WindowClosed = (int)iokit_vendor_specific_err(0x3301),
	kPIEGfxRetainedRetryMethod = kPIEGfxMethodCount + 2,
	kPIEGfxGPUSuspendMethod = kPIEGfxMethodCount + 3,
	kPIEGfxGPUSuspendIdle = 0,
	kPIEGfxGPUSuspendWaiting = 1,
	kPIEGfxGPUSuspendQuiesced = 2,
	kPIEGfxGPUSuspendRefused = 3,
	kPIEGfxGPUSuspendAckMS = 1500,
	kPIEGfxGPUSuspendMS = 1900,
	kPIEGfxDE33Windows = 12,
	kPIEGfxDE33NodeWindows = 9,
	kPIEGfxDE33MaxGuards = 320,
	kPIEGfxV3DDwellMaxMS = 1500,
};

class PIEGfxMedia;
class PIEGfxUserClient;
class IOSurface;
class IOSurfaceDisplayMemory;

#include "PIEGfxPieces.h"

class PIEGfxBuffer : public OSObject
{
	OSDeclareDefaultStructors(PIEGfxBuffer);

public:
	virtual void free(void) override;

private:
	IOReturn allocatePieces(IOOptionBits options, uint64_t length, uint64_t mask, PIEGfxPieceSize *size);

	IOMemoryDescriptor *fMemory;
	IOSurfaceDisplayMemory *fDisplay;
	OSArray *fPieces;
	bool fPrepared;
	IOOptionBits fCache;

	friend class PIEGfxController;
	friend class PIEGfxMemory;
	friend class PIEGfxUserClient;
};

class PIEGfxMemory : public IOGeneralMemoryDescriptor
{
	OSDeclareDefaultStructors(PIEGfxMemory);

public:
	bool initWith(IOMemoryDescriptor *backing, task_t task, IOOptionBits cache,
	    OSObject *owner = NULL);
	virtual void free(void) override;
	virtual IOMemoryMap *makeMapping(IOMemoryDescriptor *owner, task_t task,
	    IOVirtualAddress address, IOOptionBits options, IOByteCount offset,
	    IOByteCount length) override;
	void revoke(void);
	bool setMappingAllowed(bool allowed);
	IOMemoryDescriptor *mappedDescriptor(void);

protected:
	virtual void addMapping(IOMemoryMap *mapping) override;
	virtual IOReturn doMap(vm_map_t map, IOVirtualAddress *address, IOOptionBits options,
	    IOByteCount offset = 0, IOByteCount length = 0) override;

private:
	IOLock *fLock;
	task_t fTask;
	IOOptionBits fCache;
	_Atomic bool fRevoked;
	bool fCreating;
	bool fMappingBlocked;
	IOMemoryMap *fMapping;
	IOMemoryMap *fKernelMapping;
	IOMemoryDescriptor *fBacking;
	IOMemoryDescriptor *fThrough;
	OSObject *fBackingOwner;
};

#include "PIEGfxMemoryIndex.h"

struct PIEGfxScanoutBatch {
	struct Observation {
		PIEGfxSegment local[32];
		PIEGfxSegment *spans = local;
		uint32_t capacity = sizeof(local) / sizeof(local[0]);
		uint32_t count = 0;
		bool attempted = false;
		bool valid = false;

		Observation() = default;
		Observation(const Observation &) = delete;
		Observation &operator=(const Observation &) = delete;

		~Observation()
		{
			if (spans != local) {
				IODelete(spans, PIEGfxSegment, capacity);
			}
		}

		bool record(uint64_t bus, uint64_t length, bool allowGrowth = false)
		{
			for (uint32_t i = 0; i < count; i++) {
				if (spans[i].busAddress == bus && spans[i].length == length) {
					return true;
				}
			}
			if (count == capacity) {
				if (!allowGrowth || capacity > UINT32_MAX / 2) {
					return false;
				}
				PIEGfxSegment *expanded = IONew(PIEGfxSegment, capacity * 2);
				if (expanded == NULL) {
					return false;
				}
				for (uint32_t i = 0; i < count; i++) {
					expanded[i] = spans[i];
				}
				if (spans != local) {
					IODelete(spans, PIEGfxSegment, capacity);
				}
				spans = expanded;
				capacity *= 2;
			}
			spans[count++] = {bus, length};
			return true;
		}
	};
	Observation *observation;
	PIEGfxMemoryObject *objects[kPIEGfxMaxReleaseMemoryBatch];
	uint64_t references[kPIEGfxMaxConsoleChannels];
	uint32_t count;
	bool named;
	uint32_t spaces[kPIEGfxMaxReleaseMemoryBatch];
	uint8_t causes[kPIEGfxMaxReleaseMemoryBatch];
};

struct PIEGfxScanoutFailure {
	uint32_t cause;
	const char *reason;
	const char *detail;
	const char *source;
	uint32_t channel;
	uint32_t head;
	uint32_t word;
	uint32_t listCount;
	uint32_t planeControl;
	uint32_t rawPosition;
	uint32_t rawDimensions;
	uint32_t rawPointer[2];
	uint32_t rawPitch;
	uint32_t channelMask;
	uint32_t unstableMask;
	uint32_t range;
	uint32_t objectTarget;
	uint32_t retries;
	uint32_t firstControl;
	uint32_t captureWord;
	uint32_t capturedValue;
	uint32_t rereadValue;
	uint32_t controls[kPIEGfxMaxConsoleChannels];
	uint32_t active[kPIEGfxMaxConsoleChannels];
	uint32_t pending[kPIEGfxMaxConsoleChannels];
	uint32_t nextControl;
	uint32_t nextActive;
	uint32_t nextPending;
	uint32_t startFrames[kPIEGfxMaxConsoleChannels];
	uint32_t baselineFrames[kPIEGfxMaxConsoleChannels];
	uint32_t currentFrames[kPIEGfxMaxConsoleChannels];
	uint64_t periodTicks[kPIEGfxMaxConsoleChannels];
	uint64_t budgetTicks[kPIEGfxMaxConsoleChannels];
	uint64_t baselineAgeTicks[kPIEGfxMaxConsoleChannels];
	uint64_t elapsedTicks;
	uint64_t planeBus;
	uint64_t planeLength;
	uint64_t planePhysical;
	uint64_t objectBus;
	uint64_t objectBusLength;
	uint64_t objectPhysical;
	uint64_t objectPhysicalLength;
	bool decodeFailed;
};

class PIEGfxController : public IOService
{
	OSDeclareDefaultStructors(PIEGfxController);

public:
	virtual bool start(IOService *provider) override;
	virtual void stop(IOService *provider) override;
	virtual void free(void) override;
	virtual IOWorkLoop *getWorkLoop(void) const override;
	virtual IOReturn message(UInt32 type, IOService *provider, void *argument = NULL) override;
	virtual IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3,
	    void *p4) override;
	virtual IOReturn newUserClient(task_t task, void *securityID, UInt32 type,
	    OSDictionary *properties, IOUserClient **handler) override;
	IOReturn gated(IOReturn (^work)(void));

private:
	struct Region {
		PIEGfxRegion info;
		IOMemoryMap *mapping;
		bool v3d;
		bool mali;
		bool adreno;
	};
	struct Interrupt {
		PIEGfxInterrupt info;
		IOService *node;
		PIEGfxUserClient *client;
		_Atomic(IOFilterInterruptEventSource *) source;
		_Atomic bool enabled;
		_Atomic bool pending;
		_Atomic uint64_t count;
		_Atomic uint64_t timestamp;
		_Atomic uint64_t suppressed;
		bool suppressionLogged;
		bool ready;
		bool delivered;
		bool internal;
		bool suspendEnabled;
	};
	struct DE33Guard {
		uint64_t pa;
		uint32_t mask;
		uint32_t value;
	};
	struct ConsoleChannel {
		volatile uint32_t *list;
		volatile uint32_t *headRegister;
		uint32_t head;
		uint32_t channel;
		uint32_t control;
		uint32_t count;
		uint32_t words[kPIEGfxMaxConsoleWords];
	};
	struct ConsoleSnapshot {
		uint64_t consoleGeneration;
		uint32_t channelCount;
		uint32_t wordCount;
		uint32_t drawingWidth;
		uint32_t drawingHeight;
		bool verified;
		ConsoleChannel channels[kPIEGfxMaxConsoleChannels];
	};

	IOWorkLoop *fWorkLoop;
	IOCommandGate *fGate;
	IOWorkLoop *fInterruptWorkLoop;
	IOCommandGate *fInterruptGate;
	IOWorkLoop *fRetainedWorkLoop;
	IOTimerEventSource *fRetainedTimer;
	bool fRetainedTimerAdded;
	IOTimerEventSource *fDisplayWakeTimer;
	bool fDisplayWakeAdded;
	_Atomic bool fDisplayWakeStopping;
	uint64_t fDisplayResumeSequence;
	bool fRetainedCommitRetry;
	uint32_t fRetainedIntervalMS;
	uint64_t fRetainedRetryAt;
	uint32_t fRetainedCount;
	uint64_t fRetainedBytes;
	IOLock *fRegisterLock;
	OSArray *fNodes;
	IORegistryEntry *fV3DNode;
	IORegistryEntry *fDisplayNode;
	IORegistryEntry *fMaliNode;
	IORegistryEntry *fAdrenoNode;
	IORegistryEntry *fAdrenoGMUNode;
	struct PIEGfxAdrenoDevice *fAdreno;
	bool fAdrenoSegmentLogged, fAdrenoCoverageLogged;
	IOMemoryMap *fVOP2Mapping;
	pie_boot_display_recovery_t fVOP2Boot;
	struct pie_vop2_storage fVOP2Storage;
	IOMemoryMap *fBootFramebufferMapping;
	bool fBootRecoveryValid;
	uint32_t fBootDisplayOrdinal;
	PIEGfxBootMode fBootMode;
	pie_boot_display_t fBootDisplay;
	pie_boot_display_recovery_t fDE33Boot;
	bool fBootDisplayReady;
    bool fVOP2Ready;
    bool fVOP2Restored;
	uint32_t fVOP2BootGuards[6];
	uint32_t fVOP2BootPort;
	bool fVOP2BootGuardsValid;
    IOMemoryMap *fVOP2MMUMapping;
    PIEGfxScanoutBatch *fVOP2Batch;
    uint64_t fVOP2Safe;
    uint32_t fVOP2Frames[3];
    uint32_t fVOP2ConfigFrames;
	uint32_t fVOP2Active;
	_Atomic uint32_t fVOP2ClientIRQs[3];
	uint32_t fVOP2KernelIRQs[3];
	_Atomic uint32_t fVOP2ClientChanged[3];
    _Atomic bool fVOP2Waiting;
	IOMemoryMap *fMaliMapping;
	bool fMaliDomainHeld;
	_Atomic bool fMaliReady;
	bool fMaliProfileQualified;
	uint64_t fMaliRate;
	IOReturn fMaliPrepareError;
	_Atomic bool fMaliRetiring;
	mutable _Atomic bool fMaliFaultPending;
	_Atomic bool fMaliFaultHandled;
	_Atomic bool fMaliStuckPending;
	bool fMaliPowered;
	_Atomic bool fMaliRetired;
	_Atomic bool fMaliRetirementFailed;
	IOLock *fGPUSuspendLock;
	uint64_t fGPUSuspendSequence;
	uint32_t fGPUSuspendAnswer;
	_Atomic bool fGPUSuspendWindow;
	_Atomic bool fGPUSuspended;
	IOMemoryMap *fPMMapping;
	IOMemoryMap *fASBMapping;
	IOMemoryMap *fSMSMapping;
	IOMemoryMap *fV3DHubMapping;
	IOMemoryMap *fV3DCoreMapping;
	PIEGfxUserClient *fClients;
	PIEGfxUserClient *fGPUClient;
	PIEGfxUserClient *fDisplayClient;
	PIEGfxIndex<PIEGfxSurfaceGroup> fSurfaces;
	PIEGfxMemoryObject *fRetainedMemory;
	Region *fRegions;
	Interrupt *fInterrupts;
	uint32_t fSoC;
	uint32_t fRegionCount;
	uint32_t fInterruptCount;
	uint32_t fActiveCalls;
	uint32_t fInterruptCalls;
	uint32_t fActiveMethod;
	bool fStopping;
	bool fGateAdded;
	bool fInterruptGateAdded;
	bool fMethodActive;
	PIEGfxPieceSize fPieceSizes[kPIEGfxTargetLimit];
	bool fDisplayCallsAllowed;
	bool fV3DInterruptsAllowed;
	bool fV3DRegistersAllowed;
	bool fV3DMMIOBlockedLogged;
	bool fV3DAddressRejectedLogged;
	bool fV3DFaultLogged;
	uint64_t fSleepAssertion;
	bool fStarted;
	bool fNativeTouched;
	bool fNativeHeld;
	bool fDisplayPowerHeld;
	bool fNativePinned;
	const ConsoleSnapshot *fRestoreSnapshot;
	bool fGPUTouched;
	bool fV3DRetirementFailed;
	bool fV3DGMPDrained;
	uint8_t fV3DGMPHold;
	uint32_t fV3DGMPConfig;
	bool fSMSOffVerified;
	bool fSMSPowerOffPending;
	bool fSMSResumePending;
	uint64_t fV3DResumeDeadline;
	bool fV3DStartOff;
	uint32_t fV3DMMUTable;
	uint32_t fV3DMMUScratch;
	uint32_t fV3DMMUKnown;
	bool fV3DClockHeld;
	uint32_t fV3DSavedClockRate;
	IORecursiveLock *fFirmwareLock;
	bool fV3DTransition;
	uint32_t fV3DDwellMS;
	bool fTraceLogs;
	uint32_t fV3DPAWidth;
	PE_Video fBootVideo;
	PE_Video fConsoleVideo;
	PIEGfxBuffer *fConsoleBuffer;
	_Atomic uint64_t fConsoleGeneration;
	uint64_t fConsoleBusAddress;
	IOMemoryMap *fHVSMapping;
	ConsoleSnapshot fConsoleSnapshots[2];
	ConsoleSnapshot fBootSnapshot;
	ConsoleSnapshot fRetargetSnapshot;
	_Atomic(const ConsoleSnapshot *) fConsoleSnapshot;
	_Atomic(const ConsoleSnapshot *) fPanicSnapshot;
	uint32_t fDrawingWidth;
	uint32_t fDrawingHeight;
	bool fHaveBootVideo;
	bool fConsoleAttached;
	bool fConsoleClaimed;
	bool fPanicRegistered;
	bool fConsoleScanoutRetained;
	bool fRetargetReady;
	bool fRetargetBoot;
	bool fConsoleVisible;

	PIEGfxMedia *fMedia;
	IORegistryEntry *fDE33LCDNode;
	IOMemoryMap *fDE33Maps[kPIEGfxDE33Windows];
	DE33Guard fDE33Guards[kPIEGfxDE33MaxGuards];
	uint32_t fDE33GuardCount;
	uint64_t fDE33ConsoleBus;
	uint64_t fDE33ConsoleLength;
	uint32_t fDE33Image[PIE_DE33_OWNED_WORDS];
	uint32_t fDE33Shadow[PIE_DE33_OWNED_WORDS];
	IOSimpleLock *fDE33Lock;
	IOFilterInterruptEventSource *fDE33Source;
	bool fDE33SourceAdded;
	bool fDE33Ready;
	bool fDE33Owned;
	bool fDE33Observing;
	bool fDE33Fault;
	bool fDE33Restored;
	uint64_t fDE33Ownership;
	uint64_t fDE33Token;
	uint64_t fDE33InternalToken;
	uint64_t fDE33FrameTime;
	uint64_t fDE33UnderflowLogged;
	uint32_t fDE33Underflows;
	uint32_t fDE33UnderflowsLogged;
	uint32_t fDE33Missed;
	uint32_t fDE33Unreached;
	uint64_t fDE33UnreachedLogged;
	uint32_t fDE33Contended;
	uint64_t fDE33ContendedLogged;
	uint64_t fDE33MissedLogged;
	bool fDE33RetainedReplaced;
	IOLock *fDE33WaitLock;
	_Atomic uint32_t fDE33Waiters;
	uint32_t fDE33Spurious;
	uint32_t fDE33SpuriousRun;
	uint32_t fDE33HUDRevision;
	PIEGfxDE33Plane fDE33Planes[kPIEGfxDE33PlaneCount];
	struct pie_de33_layer fDE33Layers[kPIEGfxDE33PlaneCount];
	struct pie_de33_span fDE33Spans[kPIEGfxDE33PlaneCount];
	struct pie_de33_track fDE33Track;

	IOMemoryMap *fOVLMap;
	IOMemoryMap *fOVLTimingMap;
	uint32_t fOVLGuards[kPIEGfxOVLGuards];
	uint32_t fOVLImage[PIE_OVL_WORDS];
	uint32_t fOVLShadow[PIE_OVL_WORDS];
	IOSimpleLock *fOVLLock;
	IOFilterInterruptEventSource *fOVLSource;
	bool fOVLSourceAdded;
	bool fOVLReady;
	bool fOVLOwned;
	bool fOVLObserving;
	bool fOVLFault;
	bool fOVLRestored;
	bool fOVLStorageLogged;
	uint64_t fOVLOwnership;
	uint64_t fOVLToken;
	uint64_t fOVLFrameTime;
	uint64_t fOVLUnderflowLogged;
	uint32_t fOVLUnderflows;
	uint32_t fOVLUnderflowsLogged;
	uint32_t fOVLMissed;
	uint32_t fOVLSpurious;
	uint32_t fOVLSpuriousRun;
	PIEGfxOVLPlane fOVLPlanes[PIE_OVL_LAYERS];
	struct pie_ovl_track fOVLTrack;

	static _Atomic(PIEGfxController *) sConsoleController;

	static bool hasCompatible(IORegistryEntry *node, const char *compatible);
	static bool isEnabled(IORegistryEntry *node);
	bool discoverDevices(void);
	bool discoverHardware(void);
	IOService *mt8189Device(const char *compatible, uint64_t base, uint64_t length, unsigned interrupts) const;
	void logSharedInterrupts(void);
	bool discoverPower(void);
	bool discoverMali(void);
	bool simplePicture(void) const;
	void publishDisplayRotation(IORegistryEntry *root);
	bool prepareMali(void);
	bool initializeVOP2(void);
	bool loadBootDisplay(void);
	IOReturn loadBootRecovery(void);
	bool restoreVOP2(bool wait);
	bool vop2Restored(void);
    uint64_t retireVOP2Batch(PIEGfxScanoutBatch *batch);
    uint64_t observeVOP2(PIEGfxScanoutBatch *batch);
	void vop2FrameInterrupt(bool registersHeld = false);
	bool vop2ClientInterrupt(void) const;
	void vop2UpdateInterrupts(void);
	uint32_t vop2ClientRead(IOMemoryMap *mapping, uint32_t offset, uint32_t value) const;
	bool vop2ClientWrite(IOMemoryMap *mapping, uint32_t offset, uint32_t value);
	bool vop2Idle(void) const;
    bool vop2MMUsDisabled(void) const;
    bool vop2DisableMMUs(void);
	bool vop2WindowsDisabled(void) const;
	bool captureVOP2Guards(void);
	bool vop2GuardsUnchanged(void) const;
    bool waitVOP2(PIEGfxScanoutBatch *batch, uint64_t *safe, bool quick = false);
	static uint32_t vop2Read(void *, uint32_t);
	static void vop2Write(void *, uint32_t, uint32_t);
	static bool vop2MMUPoll(void *, uint32_t, uint32_t, uint32_t);
	bool maliReleaseSupported(void) const;
	uint32_t maliPowerState(IOReturn *status = NULL) const;
	IOReturn maliPowerMethod(uint32_t selector);
	bool retireGPU(void);
	bool maliRegistersAccessible(const Region &region) const;
	void revokeMaliMappings(void);
	bool maliMemoryReferences(PIEGfxMemoryObject *object, PIEGfxScanoutFailure *failure) const;
	bool maliSpaceReferences(PIEGfxMemoryObject *object, uint32_t spaces, uint32_t *flushed, uint32_t *failed,
	    PIEGfxScanoutFailure *failure);
	uint32_t maliExtensions(void) const
	{
		return !fMaliReady ? 0 : kPIEGfxExtensionMaliAddressSpaces |
		    (fSoC == kPIEGfxSoCRK3566 && fGPUSuspendLock != NULL ? kPIEGfxExtensionGPUSuspend : 0);
	}
	uint32_t gpuExtensions(void) const { return fAdreno != NULL ? (uint32_t)kPIEGfxExtensionAdreno : maliExtensions(); }
	bool discoverAdreno(void);
	const char *prepareAdreno(void);
	const char *publishAdrenoResources(void);
	void releaseAdreno(void);
	uint32_t adrenoPowerState(void) const;
	IOReturn adrenoPowerMethod(uint32_t operation, bool ended = false);
	IOReturn adrenoPowerOn(void);
	IOReturn adrenoPowerOff(bool ended);
	IOReturn adrenoCutOff(bool ended);
	bool retireAdreno(void);
	void maskAdrenoInterrupts(void);
	void revokeAdrenoMappings(void);
	bool adrenoTableOwned(uint64_t table) const;
	bool adrenoMemoryReferences(PIEGfxMemoryObject *object, uint32_t *flushed, PIEGfxScanoutFailure *failure);
	IOReturn adrenoTable(uint64_t space, uint64_t table);
	IOReturn adrenoFlush(uint64_t space);
	IOReturn adrenoZap(const PIEGfxMemoryObject *object, uint64_t length);
	IOReturn adrenoStartZap(const uint8_t *file, const struct PIEGfxAdrenoZap *zap);
	void adrenoGetState(PIEGfxAdrenoState *state);
	static bool adrenoFaultFilter(OSObject *owner, IOFilterInterruptEventSource *source);
	static void adrenoFaultAction(OSObject *owner, IOInterruptEventSource *source, int count);
	IOReturn gpuSuspend(void);
	IOReturn gpuSuspendWait(uint64_t sequence, uint64_t deadline);
	IOReturn gpuSuspendQuiesce(uint64_t deadline);
	IOReturn gpuResume(bool reset);
	IOReturn gpuSuspendAck(PIEGfxUserClient *client, uint64_t sequence, uint64_t result);
	IOReturn gpuSuspendPost(uint32_t index, uint64_t sequence, uint32_t flags);
	IOReturn maliGetPowerState(uint32_t *state, bool *fault = NULL, bool *inherited = NULL) const;
	IOReturn maliClockMethod(uint32_t selector, IOExternalMethodArguments *args);
	IOReturn maliQuiesce(void);
	bool maliClockValid(bool *fault = NULL) const;
	IOReturn maskMaliInterrupts(bool failed);
	bool maliDrainPending(void) const;
	bool claimMaliDrain(void);
	void drainMaliFaultMappings(void);
	void releaseMali(void);
	const char *allowedNode(IORegistryEntry *node) const;
	bool isHDMIDDC(IORegistryEntry *node) const;
	void checkPageExposure(void);
	void checkRangeExposure(IORegistryEntry *node, const char *path, unsigned reg,
	    bool translated, uint64_t base, uint64_t length);
	void releaseDevices(void);
	IORegistryEntry *targetNode(uint32_t target) const;
	IOReturn clientMethod(PIEGfxUserClient *client, IOReturn (^work)(void), uint32_t selector = kPIEGfxMethodCount);
	void finishMethod(void);
	IOReturn activeCall(PIEGfxUserClient *client, IOReturn (^work)(void), uint32_t selector = kPIEGfxMethodCount);
	IOReturn interruptCall(PIEGfxUserClient *client, uint32_t selector, uint32_t index);
	IOReturn interruptGated(IOReturn (^work)(void));
	IOReturn attachInterrupts(PIEGfxUserClient *client);
	void detachInterrupts(PIEGfxUserClient *client = NULL);
	IOReturn releaseClient(PIEGfxUserClient *client);
	IOReturn interruptMethod(uint32_t selector, uint32_t index);
	IOReturn gpuPower(uint32_t device, uint32_t operation);
    IOReturn clockMethod(uint32_t selector, IOExternalMethodArguments *args);
    void getTargets(PIEGfxInfo *info, uint32_t role) const;
    uint32_t displayTarget(void) const { return fSoC == kPIEGfxSoCRK3566 ? kPIEGfxTargetVOP2 : kPIEGfxTargetHVS; }
	IOReturn readRegisters(IOExternalMethodArguments *args);
	IOReturn writeRegisters(IOExternalMethodArguments *args, bool masked);
	uint32_t v3dPowerState(void);
	uint32_t v3dPowerStateExclusive(void);
	bool v3dReleaseSupported(void) const;
	bool retireV3D(void);
	IOReturn stopV3D(void);
	IOReturn startV3D(void);
	void recordV3DOffTime(void);
	void waitV3DOffInterval(void);
	void waitV3DSettle(void);
	IOReturn resetV3D(bool pulsePM);
	bool v3dRetired(void) const;
	IOReturn waitSMS(uint32_t state);
	IOReturn resetSMS(void);
	IOReturn quiesceV3D7(void);
	IOReturn v3dPowerMethod(uint32_t selector);
	IOReturn v3dPowerRequest(uint32_t selector);
	IOReturn firmwareProperty(uint32_t tag, void *data, uint32_t length) const;
	IOReturn v3dClockProperty(uint32_t tag, uint32_t *value) const;
	IOReturn startV3DClock(void);
	IOReturn releaseV3DClock(void);
	IOReturn v3dResetDelay(void) const;
	uint32_t pmRead(uint32_t offset) const;
	void pmWrite(uint32_t offset, uint32_t value);
	uint32_t asbRead(uint32_t offset) const;
	IOReturn controlASB(uint32_t offset, bool stop);
	IOReturn drainV3D4(void);
	IOReturn isolateV3D(void);
	IOReturn connectV3D(void);
	bool setV3DMappingAllowed(bool allowed);
	void disableV3DInterrupts(void);
	void allowV3DInterrupts(bool allowed);
	void allowV3DRegisters(bool allowed);
	bool v3dEngineAccessible(void);
	bool v3dRegistersAccessible(const Region &region);
	bool v3dRegisterWriteAllowed(const Region &region, uint32_t offset, uint32_t value, bool masked);
	void recordV3DRegisterWrite(const Region &region, uint32_t offset, uint32_t value);
	IOReturn clearV3DMMU(bool resume);
	IOReturn v3dResumeReady(void);
	IOReturn validateV3DMMUOwnership(void);
	bool v3dAddressOwned(uint64_t bus, uint64_t length) const;
	bool v3dMemoryReferences(PIEGfxMemoryObject *object, PIEGfxScanoutFailure *failure);
	IOMemoryMap *v3dGMPWindow(uint32_t *config, uint32_t *status) const;
	bool holdV3DGMP(void);
	void releaseV3DGMP(void);
	bool v3dPageReferences(PIEGfxMemoryObject *object, uint64_t bus, PIEGfxScanoutFailure *failure) const;
	void v3dPowerPhase(const char *phase, bool dwell = true) const;
	void reportV3DFault(uint32_t interrupt);
	IOReturn captureV3DDMAReach(void);
	uint64_t v3dDMAMask(void) const;
	bool initializeConsole(void);
	void stopConsole(bool reclaim = true);
	bool restoreBootConsole(void);
	bool prepareDisplayConsole(bool boot, const ConsoleSnapshot *snapshot = NULL, bool forceCopy = false);
	bool bootFramebufferRange(uint64_t *physical, uint64_t *length) const;
	bool framebufferRange(const PE_Video &video, uint64_t *physical, uint64_t *length) const;
	bool framebufferBus(uint64_t physical, uint64_t length, uint64_t *bus) const;
	void restoreConsole(const ConsoleSnapshot *snapshot);
	IOReturn restoreNative(const ConsoleSnapshot *snapshot);
	static int verifyNativeConsole(const pie_console_copy_geometry_t *, uintptr_t, void *);
	IOReturn captureDisplaySnapshot(ConsoleSnapshot *snapshot, bool boot,
	    PIEGfxScanoutFailure *failure = NULL);
	IOReturn captureConsoleSnapshot(ConsoleSnapshot *snapshot, PIEGfxScanoutFailure *failure);
	const ConsoleSnapshot *recoverDisplay(bool boot, PIEGfxMemoryObject *objects);
	bool isBootDisplay(const ConsoleSnapshot *snapshot) const;
	bool snapshotStorageCurrent(const ConsoleSnapshot *snapshot) const;
	bool snapshotCoversRunning(const ConsoleSnapshot *snapshot, PIEGfxScanoutFailure *failure = NULL) const;
	bool retargetDisplay(bool boot, PIEGfxMemoryObject *objects);
	bool blankDisplay(void);
	bool videoConsoleAbsent(void) const;
	bool retargetSafe(PIEGfxMemoryObject *objects, bool boot) const;
	void invalidateRecovery(void);
	void invalidateUnsafeRecovery(PIEGfxMemoryObject *objects);
	bool restoreDisplaySnapshot(const ConsoleSnapshot *snapshot, bool allowStop);
	bool waitDisplaySnapshot(const ConsoleSnapshot *snapshot, uint64_t limit = 0);
	bool consoleListMatches(const ConsoleChannel &saved, uint32_t listWords,
	    bool ignoreAddresses = false, PIEGfxHVSListCapture *difference = NULL) const;
	bool patchSnapshotAddresses(const ConsoleSnapshot *snapshot, const PIEGfxHVSLayout &layout,
	    uint32_t listWords);
	bool idleForConsoleRestore(const PIEGfxHVSLayout &layout, uint32_t *controls);
	bool displaySnapshotRunning(const ConsoleSnapshot *snapshot, PIEGfxScanoutFailure *failure = NULL) const;
	bool snapshotHolds(const ConsoleSnapshot *snapshot);
	bool scanoutLayout(PIEGfxHVSLayout *layout, uint32_t *listWords) const;
	uint32_t scanoutRead(uint32_t offset) const;
	void scanoutWrite(uint32_t offset, uint32_t value);
	uint32_t scanoutFrame(const PIEGfxHVSLayout &layout, uint32_t channel) const;
	void startFrameWait(const PIEGfxHVSLayout &layout, PIEGfxHVSFrameWait *wait, uint32_t *frames) const;
	bool scanoutIdle(const PIEGfxHVSLayout &layout, uint32_t channel) const;
	void stopScanoutChannel(const PIEGfxHVSLayout &layout, uint32_t channel);
	void describeMemory(PIEGfxMemoryObject *object, PIEGfxScanoutFailure *failure) const;
	void captureFailureState(PIEGfxScanoutFailure *failure) const;
	void logBusy(uint32_t selector, uint32_t handle, const PIEGfxScanoutFailure &failure) const;
	bool memoryOverlaps(PIEGfxMemoryObject *object, uint64_t bus, uint64_t length,
	    PIEGfxScanoutFailure *failure = NULL) const;
	static bool hasClientMemory(PIEGfxMemoryObject *objects, bool single);
	bool listReferences(const uint32_t *words, uint32_t count,
	    PIEGfxMemoryObject *objects, bool single, PIEGfxScanoutFailure *failure = NULL,
	    PIEGfxScanoutBatch::Observation *observation = NULL) const;
	PIEGfxHVSListStatus captureList(ConsoleChannel *channel, uint32_t listWords,
	    PIEGfxHVSListCapture *capture) const;
	bool liveListReferences(uint32_t head, uint32_t listWords,
	    PIEGfxMemoryObject *objects, bool single, bool *unstable,
	    PIEGfxScanoutFailure *failure = NULL, PIEGfxScanoutBatch *batch = NULL,
	    uint64_t *batchReferences = NULL) const;
	bool snapshotReferences(PIEGfxMemoryObject *objects, bool single,
	    PIEGfxScanoutFailure *failure = NULL) const;
	bool stateReferences(const ConsoleSnapshot *snapshot, PIEGfxMemoryObject *objects, bool single,
	    PIEGfxScanoutFailure *failure = NULL) const;
	uint32_t scanoutReferences(const PIEGfxHVSLayout &layout, uint32_t listWords,
	    PIEGfxMemoryObject *objects, bool single, uint32_t *unstable,
	    PIEGfxScanoutFailure *failure = NULL, PIEGfxScanoutBatch *batch = NULL) const;
	bool retireScanout(PIEGfxMemoryObject *objects, bool single, bool stop,
	    PIEGfxScanoutFailure *failure = NULL);
	uint64_t unreferencedBuffers(const PIEGfxScanoutBatch *batch) const;
	uint64_t retireScanoutBatch(PIEGfxScanoutBatch *batch);
	bool retireConsoleBuffer(bool stop, PIEGfxScanoutFailure *failure = NULL);
	void retainMemory(PIEGfxMemoryObject **objects, uint32_t count, const char *reason);
    uint64_t retireMemoryBatch(PIEGfxScanoutBatch *batch, PIEGfxScanoutFailure *failure = NULL);
	void cleanupMemory(PIEGfxUserClient *client, PIEGfxScanoutBatch::Observation *shared);
	bool retireRetainedMemory(PIEGfxScanoutBatch::Observation *shared = NULL);
	void releaseRetainedMemory(void);
	void publishRetainedMemory(void);
	void retainedEvent(uint32_t delayMS);
	void retainedCommit(uint32_t delayMS = kPIEGfxRetainedCommitMS);
	void armRetainedRetry(uint32_t delayMS);
	void retryRetainedMemory(const char *event, bool reset, PIEGfxScanoutBatch::Observation *shared = NULL);
	void retainedRetry(void);
	static void retainedTimerFired(OSObject *owner, IOTimerEventSource *sender);
	IOReturn consoleShown(IOExternalMethodArguments *args, PIEGfxScanoutFailure *failure);
	void consoleHidden(void);
	static void restoreSnapshot(const ConsoleSnapshot *snapshot);
	static void panicDisplay(void);
	void postInterrupts(void);
	volatile uint32_t *de33Register(uint64_t pa) const;
	bool de33Raw(uint64_t pa, uint32_t *value) const;
	bool de33Put(uint64_t pa, uint32_t value);
	bool de33LCDAccessible(void) const;
	bool de33Accessible(void) const;
	bool de33DMAUnchanged(void) const;
	bool de33Expect(uint64_t pa, uint32_t mask, uint32_t value) const;
	bool de33ProfileMatches(void) const;
	bool de33AddGuard(uint64_t pa, uint32_t mask);
	bool de33BuildGuards(void);
	bool de33GuardsUnchanged(void) const;
	bool de33ReadOwned(uint32_t *words) const;
	bool de33TakeWindows(void);
	bool loadDE33Boot(void);
	bool de33RecoveryMatches(void) const;
	bool captureDE33(void);
	bool initializeDE33(void);
	uint32_t ovlLine(void) const;
	void ovlReadWords(uint32_t *words) const;
	bool ovlProfileMatches(void) const;
	void ovlReadTiming(void);
	bool captureOVL(void);
	bool initializeOVL(void);
	bool ovlObserveLocked(uint64_t now, bool signal);
	static bool ovlFilter(OSObject *owner, IOFilterInterruptEventSource *source);
	static void ovlAction(OSObject *owner, IOInterruptEventSource *source, int count);
	void ovlLatchFault(const char *reason);
	IOReturn startOVL(void);
	void stopOVLObserver(void);
	void stopOVL(void);
	void freeOVL(void);
	void ovlState(PIEGfxOVLState *state);
	IOReturn ovlWrite(const uint32_t *words, uint64_t token, uint32_t hud, const struct pie_ovl_span *spans);
	bool ovlWaitApplied(void);
	IOReturn ovlResolve(PIEGfxUserClient *client, const PIEGfxOVLPlane *plane, struct pie_ovl_layer *layer,
	    struct pie_ovl_span *span);
	IOReturn ovlSubmit(PIEGfxUserClient *client, const PIEGfxOVLPlan *plan, PIEGfxOVLState *state);
	bool restoreOVL(void);
	bool ovlRestored(void) const;
	uint64_t retireOVLBatch(PIEGfxScanoutBatch *batch);
	uint32_t ovlExtensions(void) const { return fOVLReady ? kPIEGfxExtensionOVL : 0; }
	bool displayReady(void) const;
	uint32_t de33Extensions(void) const { return fDE33Ready ? kPIEGfxExtensionDE33 : 0; }
	uint32_t displayExtensions(void) const
	{
		return de33Extensions() | ovlExtensions() | (fVOP2Ready && fDisplayWakeAdded ? kPIEGfxExtensionDisplayResume : 0);
	}
	bool startDisplayWake(void);
	void stopDisplayWake(void);
	IOReturn displayResumePost(void);
	static void displayWakeFired(OSObject *owner, IOTimerEventSource *sender);
	bool de33Line(uint32_t *line) const;
	bool de33ObserveLocked(uint64_t now, bool signal);
	IOReturn startDE33(void);
	void stopDE33Observer(void);
	void stopDE33(void);
	bool internalInterruptMethod(uint32_t selector, uint32_t index, IOReturn *result);
	void de33State(PIEGfxDE33State *state);
	bool de33WaitLine(const struct pie_de33_window &window, uint32_t deadlineFrames);
	IOReturn de33Write(const uint32_t *words, uint64_t token, uint32_t hud,
	    const struct pie_de33_span *spans, bool full, struct pie_de33_window *window);
	void de33CountUnreached(void);
	void de33CountContended(void);
	void de33WakeWaiters(void);
	bool de33SleepFrame(uint64_t frame, uint64_t deadline);
	bool de33WaitWindow(const struct pie_de33_window &window, uint64_t reach, uint32_t *woke);
	IOReturn de33SubmitWindow(PIEGfxUserClient *client, const PIEGfxDE33Plan *plan, PIEGfxDE33State *state);
	IOReturn de33WriteRetry(const uint32_t *words, uint64_t token, uint32_t hud, bool full);
	bool de33WaitTrack(bool settled, uint64_t token, uint32_t milliseconds);
	IOReturn de33Submit(PIEGfxUserClient *client, const PIEGfxDE33Plan *plan, PIEGfxDE33State *state,
	    struct pie_de33_window *window);
	IOReturn de33Resolve(PIEGfxUserClient *client, const PIEGfxDE33Plane *plane,
	    struct pie_de33_layer *layer, struct pie_de33_span *span);
	bool restoreDE33(void);
	bool de33Restored(void) const;
	uint64_t retireDE33Batch(PIEGfxScanoutBatch *batch);
	bool de33HardwareReferences(uint64_t start, uint64_t end, bool *unknown) const;
	void getTargetsExtended(PIEGfxInfoExtended *info, uint32_t role) const;
	static bool de33Filter(OSObject *owner, IOFilterInterruptEventSource *source);
	static void de33Action(OSObject *owner, IOInterruptEventSource *source, int count);
	static bool interruptFilter(OSObject *owner, IOFilterInterruptEventSource *source);
	static void interruptAction(OSObject *owner, IOInterruptEventSource *source, int count);

	friend class PIEGfxUserClient;
};

class PIEGfxUserClient : public IOUserClient
{
	OSDeclareDefaultStructors(PIEGfxUserClient);

public:
	bool initWith(PIEGfxController *controller, task_t task, void *securityID, UInt32 type);
	virtual IOReturn clientClose(void) override;
	virtual IOReturn clientDied(void) override;
	virtual void free(void) override;
	virtual IOReturn externalMethod(uint32_t selector, IOExternalMethodArguments *args,
	    IOExternalMethodDispatch *dispatch, OSObject *target, void *reference) override;
	virtual IOReturn clientMemoryForType(UInt32 type, IOOptionBits *options,
	    IOMemoryDescriptor **memory) override;
	virtual IOReturn registerNotificationPort(mach_port_t port, UInt32 type,
	    io_user_reference_t refCon) override;

private:
	typedef PIEGfxMemoryObject MemoryObject;

	PIEGfxController *fController;
	task_t fTask;
	IOSharedDataQueue *fQueue;
	PIEGfxMemory *fQueueMemory;
	PIEGfxMemory *fRegionMemory[kPIEGfxMaxRegions];
	mach_port_t fPort;
	bool fNotificationsClosed;
	bool fClosed;
	IOReturn fReleaseResult;
	_Atomic bool fReleaseComplete;
	bool fNativeAccess;
	uint32_t fRole;
	bool fRegistered;
	PIEGfxUserClient *fNextClient;
	bool fGPUAccess;
	PIEGfxIndex<MemoryObject> fHandles;
	PIEGfxIndex<PIEGfxV3DPage> fV3DPages;
	MemoryObject *fClosingMemory;
	uint64_t fMemoryBytes;
	uint64_t fMemoryLimit;
	uint32_t fNextMemoryHandle;
	uint32_t fConsoleHandle;
	uint32_t fExtensions;

	IOReturn close(void);
	bool resourceAllowed(uint32_t selector, IOExternalMethodArguments *args) const;
	IOReturn displayStatus(void) const;
	void cleanup(void);
	void cleanupNotifications(void);
	void revokeMemory(PIEGfxMemory *memory);
	bool post(const PIEGfxEvent *event);
	IOReturn syncBuffer(IOExternalMethodArguments *args);
	IOReturn allocateBuffer(IOExternalMethodArguments *args);
	IOReturn createBuffer(const PIEGfxAllocateBufferRequest *request, MemoryObject **output);
	IOReturn setConsoleMode(IOExternalMethodArguments *args, PIEGfxScanoutFailure *failure);
	IOReturn reuseConsoleBuffer(MemoryObject **output);
	IOReturn importSurface(IOExternalMethodArguments *args);
	IOReturn getSegments(IOExternalMethodArguments *args);
	IOReturn freeMemory(uint32_t handle, bool surface, PIEGfxScanoutFailure *failure);
	IOReturn releaseMemoryBatch(IOExternalMethodArguments *args);
	IOReturn releaseMaliMemoryBatch(IOExternalMethodArguments *args);
	IOReturn adrenoMethod(uint32_t selector, IOExternalMethodArguments *args);
	IOReturn releaseHandles(uint32_t count, const uint32_t *handles, const uint32_t *spaces,
	    PIEGfxReleaseMemoryBatchResults *output);
	IOReturn checkMemoryLimit(uint64_t length) const;
	IOReturn memoryLimit(IOExternalMethodArguments *args);
	IOReturn collectSegments(MemoryObject *object, IORegistryEntry *target);
	IOReturn validateV3DMemory(const MemoryObject *object) const;
	IOReturn validateDE33Memory(const MemoryObject *object) const;
	IOReturn validateOVLMemory(const MemoryObject *object) const;
	IOReturn publishMemory(MemoryObject *object);
	bool indexSurface(MemoryObject *object);
	bool indexV3DPages(MemoryObject *object);
	void removeV3DPages(MemoryObject *object);
	MemoryObject *findMemory(uint32_t handle) const;
	void releaseMemory(MemoryObject *object);
	void consolidateDisplayImports(void);
	void unlinkMemory(MemoryObject *object);
	static void destroyMemory(MemoryObject *object);
#define PIEGFX_DECLARE(name, roles, si, in, so, out) \
    static IOReturn s##name(OSObject *, void *, IOExternalMethodArguments *);
    PIEGFX_METHODS(PIEGFX_DECLARE)
#undef PIEGFX_DECLARE
	IOReturn dispatch(uint32_t selector, IOExternalMethodArguments *args);
	IOReturn dispatchSlow(uint32_t selector, IOExternalMethodArguments *args, PIEGfxScanoutFailure *failure);
	struct Method { IOExternalMethodDispatch dispatch; uint32_t roles; };
	static const Method sMethods[kPIEGfxMethodCount];

	friend class PIEGfxController;
};

#endif

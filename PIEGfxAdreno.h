/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */
#ifndef PIE_GFX_ADRENO_H
#define PIE_GFX_ADRENO_H

#include <stddef.h>
#include <stdint.h>

enum {
	kAdrenoBlockGCC = 0,
	kAdrenoBlockGPUCC = 1,
	kAdrenoBlockSMMU = 2,
	kAdrenoBlockGMU = 3,
	kAdrenoBlockGPU = 4,
	kAdrenoBlockVotes = 5,
	kAdrenoBlockCount = 6,

	kAdrenoGCCBase = 0x00100000,
	kAdrenoGCCSize = 0x001F0000,
	kAdrenoGPUCCBase = 0x03D90000,
	kAdrenoGPUCCSize = 0x9000,
	kAdrenoSMMUBase = 0x03DA0000,
	kAdrenoSMMUSize = 0x10000,
	kAdrenoGPUBase = 0x03D00000,
	kAdrenoGMUBase = 0x03D6A000,
	kAdrenoGMUSize = 0x26000,
	kAdrenoVotesBase = 0x03DE0000,
};

enum {
	kAdrenoSpaceDriver = 0,
	kAdrenoSpaceClient = 1,
	kAdrenoSpaceGMU = 2,
	kAdrenoSpaceCount = 3,
};

enum PIEGfxAdrenoStep {
	kAdrenoDone = 0,
	kAdrenoStepBusClock,
	kAdrenoStepCXOn,
	kAdrenoStepGMURate,
	kAdrenoStepGMUClock,
	kAdrenoStepSMMULayout,
	kAdrenoStepSMMUStreams,
	kAdrenoStepSMMUSync,
	kAdrenoStepGXOff,
	kAdrenoStepCXOff,
	kAdrenoStepKeptOff,
	kAdrenoStepCount,
};

static inline const char *
piegfxAdrenoStepName(uint32_t step)
{
	static const char *const names[kAdrenoStepCount] = {
		"done", "bus clocks", "CX power on", "GMU clock rate", "GMU clocks", "SMMU layout",
		"SMMU streams", "SMMU sync", "GX power off", "CX power off", "kept off",
	};
	return step < kAdrenoStepCount ? names[step] : "unknown";
}

enum {
	kGCCPLLVotes = 0x52018,
	kGCCGPLL0 = 1U << 0,
	kGCCGPLL0Votes = 0x52000,
	kGCCGPLL0ToGPU = 1U << 15,
	kGCCGPLL0DivToGPU = 1U << 16,
	kGCCGPUConfigAHB = 0x71004,
	kGCCGPUMemNoC = 0x7100C,
	kGCCGPUSnoopDVM = 0x71018,
	kGCCGPUMisc = 0x71028,
	kGCCGPUMiscValue = 3,
	kGCCGPUAXI = 0x71154,

	kGPUCCGXDomain = 0x100C,
	kGPUCCGXConfig = 0x1010,
	kGPUCCCXDomain = 0x106C,
	kGPUCCAHB = 0x1078,
	kGPUCCGMU = 0x1098,
	kGPUCCXO = 0x109C,
	kGPUCCGMURate = 0x1120,
	kGPUCCGXClamp = 0x1508,
	kGPUCCCXStatus = 0x1540,

	kBranchOn = 1U << 0,
	kBranchHardware = 1U << 1,
	kBranchDelays = 0xFFU << 4,
	kBranchState = 7U << 28,
	kBranchStateOn = 2U << 28,
	kBranchOff = 1U << 31,

	kRateCommand = 0,
	kRateConfig = 4,
	kRateUpdate = 1U << 0,
	kRateConfigMask = 0x1FU | 7U << 8 | 3U << 12 | 1U << 20,
	kRateGMU200MHz = 6U << 8 | 2U,

	kDomainCollapse = 1U << 0,
	kDomainHardware = 1U << 1,
	kDomainOverride = 1U << 2,
	kDomainWaits = 0xFFFU << 12,
	kDomainWaitsValue = 2U << 20 | 8U << 16 | 2U << 12,
	kDomainOn = 1U << 31,
	kDomainConfigDown = 1U << 15,

	kGMUReset = 0x5000 * 4,
	kGMUKeepAlive = 0x50C3 * 4,
	kGMUCoresState = 0x50D0 * 4,
	kGMUCoresNoPower = 1U << 6,
	kGMUCoresNoClock = 1U << 7,
	kGMUVoteState = 0x50EC * 4,
	kGMUInterruptMask = 0x9306 * 4,
	kGMUBusy = 0x930C * 4,
	kGMUFence = 0x9310 * 4,
	kGMUFenceClear = 0x9314 * 4,
	kGMUFenceClearAll = 7,

	kVotesIdle = 1U << 0,
	kVotesFirst = 0x0346 * 4,
	kVotesStride = 0x00A8 * 4,
	kVotesGroups = 4,

	kGPUCoresHalt = 0x0016 * 4,
	kGPUCoresHalted = 0x0017 * 4,
	kGPUBusHalt = 0x3C45 * 4,
	kGPUBusHalted = 0x3C46 * 4,
	kGPUHaltClients = 1U << 0,
	kGPUHaltRequests = 1U << 1,
	kGPUCoresReset = 0x0043 * 4,
	kGPUCommands = 0x0808 * 4,
	kGPUCommandsHalt = 3,
	kGPUSize = kGPUBusHalted + 4,

	kSMMUControl = 0x00,
	kSMMUClientsOff = 1U << 0,
	kSMMUFaultReport = 1U << 1,
	kSMMUFaultInterrupt = 1U << 2,
	kSMMUConfigReport = 1U << 4,
	kSMMUConfigInterrupt = 1U << 5,
	kSMMUUnmatchedFault = 1U << 10,
	kSMMUPrivate = 3U << 11,
	kSMMUBroadcast = 7U << 13,
	kSMMUAuxiliary = 0x10,
	kSMMUAuxUnmatched = 1U << 8,
	kSMMUAuxLocked = 1U << 26,
	kSMMUID0 = 0x20,
	kSMMUID1 = 0x24,
	kSMMUID7 = 0x3C,
	kSMMUFaultAddress = 0x40,
	kSMMUFaultStatus = 0x48,
	kSMMUFaultStream = 0x54,
	kSMMUInvalidateAll = 0x68,
	kSMMUInvalidateHypervisor = 0x6C,
	kSMMUSync = 0x70,
	kSMMUSyncStatus = 0x74,
	kSMMUMatch = 0x800,
	kSMMUMatchValid = 1U << 31,
	kSMMURoute = 0xC00,
	kSMMURouteMask = 3U << 16,
	kSMMURouteTranslate = 0U << 16,
	kSMMURouteFault = 2U << 16,

	kSMMUBankKind = 0x000,
	kSMMUBankStream = 0x400,
	kSMMUBankWidth = 0x800,
	kSMMUBankStage1 = 1U << 16 | 0xFU << 12 | 3U << 8,
	kSMMUBank64Bit = 1U << 0,

	kBankControl = 0x00,
	kBankTranslate = 1U << 0,
	kBankRemap = 1U << 1,
	kBankAccessFlag = 1U << 2,
	kBankFaultReport = 1U << 5,
	kBankFaultInterrupt = 1U << 6,
	kBankHitUnderFault = 1U << 8,
	kBankPrivateASID = 1U << 12,
	kBankAuxiliary = 0x04,
	kBankPrefetch = 1U << 1,
	kBankTables2 = 0x10,
	kBankTables2Value = 7U << 15 | 1U << 4 | 1U,
	kBankLower = 0x20,
	kBankUpper = 0x28,
	kBankTables = 0x30,
	kBankLowerOff = 1U << 7,
	kBankUpperOff = 1U << 23,

	kBankTablesValue = 16U | 2U << 12 | 16U << 16 | 2U << 28 | 2U << 30,
	kBankAttributes = 0x38,
	kBankAttributesValue = 0xF404FF44,
	kBankFault = 0x58,
	kBankFaultBits = 0x800001FEU,
	kBankFaultAddress = 0x60,
	kBankFaultSyndrome = 0x68,

	kAdrenoBankGPU = 0,
	kAdrenoBankGMU = 1,
	kAdrenoBankCount = 2,
	kAdrenoStreamGPU = 0,
	kAdrenoStreamGPUMask = 0x401,
	kAdrenoStreamGMU = 5,
	kAdrenoStreamGMUMask = 0x400,
};

#define kAdrenoAddressMask      ((1ULL << 36) - 1)
#define kAdrenoTableAlignment   4096ULL

enum PIEGfxAdrenoRegister {
	kAdrenoNoteMatch = 0,
	kAdrenoNoteRoute,
	kAdrenoNoteControl,
	kAdrenoNoteBankKind,
	kAdrenoNoteBankWidth,
	kAdrenoNoteBankTables,
	kAdrenoNoteBankControl,
	kAdrenoNoteKinds,
};

static inline const char *
piegfxAdrenoNoteName(uint32_t kind)
{
	static const char *const names[kAdrenoNoteKinds] = {
		"match", "route", "control", "bank kind", "bank width", "bank tables", "bank control",
	};
	return kind < kAdrenoNoteKinds ? names[kind] : "unknown";
}

enum {
	kAdrenoNotes = 64,
	kAdrenoLookGroups = 128,
};

struct PIEGfxAdrenoNote {
	uint8_t kind;
	uint8_t index;
	bool failed;
	uint32_t wrote, read;
};

struct PIEGfxAdrenoLook {
	bool valid;
	uint32_t domain;
	uint32_t id0, id1, id7, control, auxiliary, fault;
	uint32_t groups;
	uint32_t match[kAdrenoLookGroups], route[kAdrenoLookGroups];
	uint32_t noteCount, notesLost;
	PIEGfxAdrenoNote notes[kAdrenoNotes];
};

enum {
	kAdrenoMissingClocks = 1U << 0,
	kAdrenoMissingVotes = 1U << 1,
	kAdrenoMissingCores = 1U << 2,
	kAdrenoMissingClients = 1U << 3,
	kAdrenoMissingRequests = 1U << 4,
	kAdrenoMissingMemory = 1U << 5,
	kAdrenoMissingPower = 1U << 6,
	kAdrenoHaltWait = 20000,
	kAdrenoVotesWait = 10000,
	kAdrenoResetWait = 100,
	kAdrenoLeaveWait = 5000,
};

struct PIEGfxAdrenoCut {
	bool cores;
	uint32_t missing;
	uint32_t state, voteState, busy, votes;
	uint32_t coresTime, clientsTime, requestsTime;

	bool
	keepsOff(bool ended) const
	{
		return ended || (missing & ~(uint32_t)(kAdrenoMissingVotes | kAdrenoMissingCores)) != 0;
	}

	bool
	retired(void) const
	{
		return (missing & (kAdrenoMissingMemory | kAdrenoMissingPower)) != (kAdrenoMissingMemory | kAdrenoMissingPower);
	}
};

struct PIEGfxAdrenoFault {
	uint32_t status, syndrome, stream;
	uint64_t address;
};

template <class Bus>
class PIEGfxAdrenoUnit
{
public:
	uint32_t
	powerOn(Bus &bus)
	{
		forgetLayout();
		fLook.valid = false;
		fLook.noteCount = fLook.notesLost = 0;
		if (!(bus.read(kAdrenoBlockGCC, kGCCPLLVotes) & kGCCGPLL0)) {
			return kAdrenoStepBusClock;
		}
		set(bus, kAdrenoBlockGCC, kGCCGPUConfigAHB, 0, kBranchOn);
		if (!branchWait(bus, kAdrenoBlockGCC, kGCCGPUConfigAHB)) {
			return kAdrenoStepBusClock;
		}
		fLook.domain = bus.read(kAdrenoBlockGPUCC, kGPUCCCXStatus);
		set(bus, kAdrenoBlockGCC, kGCCGPLL0Votes, 0, kGCCGPLL0ToGPU | kGCCGPLL0DivToGPU);
		set(bus, kAdrenoBlockGCC, kGCCGPUMisc, 0, kGCCGPUMiscValue);
		set(bus, kAdrenoBlockGPUCC, kGPUCCGXDomain, kDomainHardware | kDomainOverride | kDomainWaits,
		    kDomainWaitsValue);
		set(bus, kAdrenoBlockGPUCC, kGPUCCCXDomain, kDomainHardware | kDomainOverride | kDomainWaits,
		    kDomainWaitsValue);
		set(bus, kAdrenoBlockGPUCC, kGPUCCCXDomain, kDomainCollapse, 0);
		bus.delay(1);
		if (!poll(bus, kAdrenoBlockGPUCC, kGPUCCCXStatus, kDomainOn, kDomainOn, 2000)) {
			return kAdrenoStepCXOn;
		}
		bus.delay(1);

		set(bus, kAdrenoBlockGPUCC, kGPUCCGMURate + kRateConfig, kRateConfigMask, kRateGMU200MHz);
		set(bus, kAdrenoBlockGPUCC, kGPUCCGMURate + kRateCommand, 0, kRateUpdate);
		if (!poll(bus, kAdrenoBlockGPUCC, kGPUCCGMURate + kRateCommand, kRateUpdate, 0, 500)) {
			return kAdrenoStepGMURate;
		}
		set(bus, kAdrenoBlockGPUCC, kGPUCCAHB, 0, kBranchOn);
		bus.delay(10);
		set(bus, kAdrenoBlockGPUCC, kGPUCCGMU, kBranchDelays, kBranchDelays | kBranchOn);
		set(bus, kAdrenoBlockGPUCC, kGPUCCXO, 0, kBranchOn);
		if (!branchWait(bus, kAdrenoBlockGPUCC, kGPUCCGMU) || !branchWait(bus, kAdrenoBlockGPUCC, kGPUCCXO)) {
			return kAdrenoStepGMUClock;
		}
		static const uint32_t buses[] = { kGCCGPUAXI, kGCCGPUMemNoC, kGCCGPUSnoopDVM };
		for (uint32_t branch : buses) {
			set(bus, kAdrenoBlockGCC, branch, 0, kBranchOn);
			if (!branchWait(bus, kAdrenoBlockGCC, branch)) {
				return kAdrenoStepBusClock;
			}
		}
		return translationOn(bus);
	}

	uint32_t
	isolate(Bus &bus)
	{
		if (fBankBase == 0) {
			return kAdrenoDone;
		}
		uint32_t step = kAdrenoDone;
		for (uint32_t i = 0; i < fGroups; i++) {
			if (!routeFault(bus, i)) {
				step = kAdrenoStepSMMUStreams;
			}
		}
		for (uint32_t bank = 0; bank < kAdrenoBankCount; bank++) {
			bankWrite(bus, bank, kBankTables, kBankTablesValue | kBankLowerOff | kBankUpperOff);
			bankWrite64(bus, bank, kBankLower, 0);
			bankWrite64(bus, bank, kBankUpper, 0);
		}
		uint32_t flushed = flush(bus);
		return step != kAdrenoDone ? step : flushed;
	}

	uint32_t
	cutOff(Bus &bus, PIEGfxAdrenoCut *cut)
	{
		*cut = {};
		if (managementReady(bus) && (bus.read(kAdrenoBlockGCC, kGCCGPUMemNoC) & kBranchOn)) {
			quiet(bus, cut);
		} else {
			cut->missing |= kAdrenoMissingClocks;
		}
		uint32_t isolated = isolate(bus), off = powerOff(bus);
		cut->missing |= (isolated != kAdrenoDone ? (uint32_t)kAdrenoMissingMemory : 0) |
		    (off != kAdrenoDone ? (uint32_t)kAdrenoMissingPower : 0);
		return isolated != kAdrenoDone ? isolated : off;
	}

	uint32_t
	powerOff(Bus &bus)
	{
		uint32_t step = kAdrenoDone;
		forgetLayout();
		if (bus.read(kAdrenoBlockGPUCC, kGPUCCCXStatus) & kDomainOn) {
			if (managementReady(bus)) {
				bus.write(kAdrenoBlockGMU, kGMUReset, 1);
				(void)bus.read(kAdrenoBlockGMU, kGMUReset);
			}
			set(bus, kAdrenoBlockGPUCC, kGPUCCGXDomain, kDomainHardware, kDomainCollapse);
			bus.delay(1);
			if (!poll(bus, kAdrenoBlockGPUCC, kGPUCCGXConfig, kDomainConfigDown, kDomainConfigDown, 2000) &&
			    coresPowered(bus)) {
				step = kAdrenoStepGXOff;
			}
			set(bus, kAdrenoBlockGPUCC, kGPUCCGXClamp, 0, 1);
		}
		static const uint32_t buses[] = { kGCCGPUSnoopDVM, kGCCGPUMemNoC, kGCCGPUAXI };
		for (uint32_t branch : buses) {
			set(bus, kAdrenoBlockGCC, branch, kBranchOn, 0);
		}
		static const uint32_t branches[] = { kGPUCCXO, kGPUCCGMU, kGPUCCAHB };
		for (uint32_t branch : branches) {
			set(bus, kAdrenoBlockGPUCC, branch, kBranchOn, 0);
		}
		set(bus, kAdrenoBlockGPUCC, kGPUCCCXDomain, 0, kDomainCollapse);
		bus.delay(1);
		if (!poll(bus, kAdrenoBlockGPUCC, kGPUCCCXStatus, kDomainOn, 0, 100000) && step == kAdrenoDone) {
			step = kAdrenoStepCXOff;
		}
		set(bus, kAdrenoBlockGCC, kGCCGPLL0Votes, kGCCGPLL0ToGPU | kGCCGPLL0DivToGPU, 0);
		return step;
	}

	static bool
	coresPowered(Bus &bus)
	{
		return (bus.read(kAdrenoBlockGPUCC, kGPUCCGXDomain) & kDomainOn) != 0;
	}

	static bool
	coresLeave(Bus &bus, uint32_t *time)
	{
		for (*time = 0;; ++*time) {
			if (!coresPowered(bus)) {
				return true;
			}
			if (*time >= kAdrenoLeaveWait) {
				return false;
			}
			bus.delay(1);
		}
	}

	static void
	observe(Bus &bus, PIEGfxAdrenoCut *cut)
	{
		if (managementReady(bus)) {
			cut->state = bus.read(kAdrenoBlockGMU, kGMUCoresState);
			cut->voteState = bus.read(kAdrenoBlockGMU, kGMUVoteState);
			cut->busy = bus.read(kAdrenoBlockGMU, kGMUBusy);
			cut->votes = votesPending(bus, 0);
		}
	}

	uint32_t
	tableSet(Bus &bus, uint32_t space, uint64_t table, bool powered)
	{
		fTables[space] = table;
		if (!powered) {
			return kAdrenoDone;
		}
		uint32_t bank = space == kAdrenoSpaceGMU ? kAdrenoBankGMU : kAdrenoBankGPU;
		if (table == 0) {
			bankWrite(bus, bank, kBankTables, tables(bank));
			(void)bankRead(bus, bank, kBankTables);
			bankWrite64(bus, bank, half(space), entry(space));
		} else {
			bankWrite64(bus, bank, half(space), entry(space));
			bankWrite(bus, bank, kBankTables, tables(bank));
			(void)bankRead(bus, bank, kBankTables);
		}
		return flush(bus);
	}

	const PIEGfxAdrenoLook &look(void) const { return fLook; }

	uint64_t table(uint32_t space) const { return fTables[space]; }
	void forgetTables(void) { fTables[0] = fTables[1] = fTables[2] = 0; }

	uint64_t
	currentClientTable(Bus &bus) const
	{
		uint64_t low = bankRead(bus, kAdrenoBankGPU, kBankLower);
		return (low | (uint64_t)bankRead(bus, kAdrenoBankGPU, kBankLower + 4) << 32) & 0xFFFFFFFFF000ULL;
	}

	uint32_t
	flush(Bus &bus) const
	{
		bus.write(kAdrenoBlockSMMU, kSMMUInvalidateAll, 0);
		bus.write(kAdrenoBlockSMMU, kSMMUSync, 0);
		return poll(bus, kAdrenoBlockSMMU, kSMMUSyncStatus, 1, 0, 100000) ? kAdrenoDone : kAdrenoStepSMMUSync;
	}

	bool
	takeFault(Bus &bus, uint32_t bank, PIEGfxAdrenoFault *fault) const
	{
		if (fBankBase == 0) {
			return false;
		}
		uint32_t status = bankRead(bus, bank, kBankFault);
		if ((status & kBankFaultBits) == 0) {
			return false;
		}
		fault->status = status;
		fault->syndrome = bankRead(bus, bank, kBankFaultSyndrome);
		fault->stream = bus.read(kAdrenoBlockSMMU, fPage + kSMMUBankStream + 4 * bank);
		fault->address = bankRead(bus, bank, kBankFaultAddress) |
		    (uint64_t)bankRead(bus, bank, kBankFaultAddress + 4) << 32;
		bankWrite(bus, bank, kBankFault, status);
		return true;
	}

	bool
	takeGlobalFault(Bus &bus, PIEGfxAdrenoFault *fault) const
	{
		uint32_t status = bus.read(kAdrenoBlockSMMU, kSMMUFaultStatus);
		if (status == 0) {
			return false;
		}
		fault->status = status;
		fault->syndrome = 0;
		fault->stream = bus.read(kAdrenoBlockSMMU, kSMMUFaultStream);
		fault->address = bus.read(kAdrenoBlockSMMU, kSMMUFaultAddress) |
		    (uint64_t)bus.read(kAdrenoBlockSMMU, kSMMUFaultAddress + 4) << 32;
		bus.write(kAdrenoBlockSMMU, kSMMUFaultStatus, status);
		return true;
	}

private:
	uint64_t fTables[kAdrenoSpaceCount];
	uint32_t fPage, fBankBase, fBanks, fGroups;
	PIEGfxAdrenoLook fLook;

	void forgetLayout(void) { fPage = fBankBase = fBanks = fGroups = 0; }

	static void
	set(Bus &bus, uint32_t block, uint32_t offset, uint32_t clear, uint32_t bits)
	{
		bus.write(block, offset, (bus.read(block, offset) & ~clear) | bits);
		(void)bus.read(block, offset);
	}

	static bool
	poll(Bus &bus, uint32_t block, uint32_t offset, uint32_t mask, uint32_t value, uint32_t microseconds)
	{
		for (uint32_t t = 0;; t++) {
			if ((bus.read(block, offset) & mask) == value) {
				return true;
			}
			if (t == microseconds) {
				return false;
			}
			bus.delay(1);
		}
	}

	static bool
	managementReady(Bus &bus)
	{
		return (bus.read(kAdrenoBlockGPUCC, kGPUCCCXStatus) & kDomainOn) &&
		    (bus.read(kAdrenoBlockGPUCC, kGPUCCAHB) & kBranchOn) &&
		    (bus.read(kAdrenoBlockGPUCC, kGPUCCGMU) & (kBranchOn | kBranchOff)) == kBranchOn;
	}

	static bool
	answers(Bus &bus, uint32_t block, uint32_t offset, uint32_t bits, uint32_t most, uint32_t *time)
	{
		for (;; ++*time) {
			if ((bus.read(block, offset) & bits) == bits) {
				return true;
			}
			if (*time >= most) {
				return false;
			}
			bus.delay(1);
		}
	}

	static uint32_t
	votesPending(Bus &bus, uint32_t most)
	{
		uint32_t pending = 0;
		for (uint32_t group = 0; group < kVotesGroups; group++) {
			uint32_t time = 0;
			if (!answers(bus, kAdrenoBlockVotes, kVotesFirst + group * kVotesStride, kVotesIdle, most, &time)) {
				pending |= 1U << group;
			}
		}
		return pending;
	}

	static bool
	coresReady(Bus &bus)
	{
		return coresPowered(bus) &&
		    (bus.read(kAdrenoBlockGMU, kGMUCoresState) & (kGMUCoresNoPower | kGMUCoresNoClock)) == 0;
	}

	static bool
	coresWrite(Bus &bus, uint32_t offset, uint32_t value)
	{
		if (!coresReady(bus)) {
			return false;
		}
		bus.write(kAdrenoBlockGPU, offset, value);
		if (coresReady(bus)) {
			(void)bus.read(kAdrenoBlockGPU, offset);
		}
		return true;
	}

	static bool
	coresHalt(Bus &bus, PIEGfxAdrenoCut *cut)
	{
		bool asked = false;
		for (;; ++cut->coresTime) {
			if (!coresPowered(bus)) {
				return true;
			}
			if (!cut->cores) {
				cut->cores = coresWrite(bus, kGPUCommands, kGPUCommandsHalt);
			}
			if (cut->cores && !asked) {
				asked = coresWrite(bus, kGPUCoresHalt, 1);
			}
			if (asked && coresReady(bus) && (bus.read(kAdrenoBlockGPU, kGPUCoresHalted) & 1)) {
				return true;
			}
			if (cut->coresTime >= kAdrenoHaltWait) {
				return !asked;
			}
			bus.delay(1);
		}
	}

	static void
	quiet(Bus &bus, PIEGfxAdrenoCut *cut)
	{
		observe(bus, cut);

		bus.write(kAdrenoBlockGMU, kGMUInterruptMask, UINT32_MAX);
		bus.write(kAdrenoBlockGMU, kGMUFenceClear, kGMUFenceClearAll);
		bus.write(kAdrenoBlockGMU, kGMUFence, 0);
		(void)bus.read(kAdrenoBlockGMU, kGMUFence);
		cut->cores = coresWrite(bus, kGPUCommands, kGPUCommandsHalt);

		bus.write(kAdrenoBlockGMU, kGMUKeepAlive, 0);
		(void)bus.read(kAdrenoBlockGMU, kGMUKeepAlive);
		(void)votesPending(bus, kAdrenoVotesWait);
		bus.write(kAdrenoBlockGMU, kGMUReset, 1);
		(void)bus.read(kAdrenoBlockGMU, kGMUReset);
		if (votesPending(bus, kAdrenoVotesWait) != 0) {
			cut->missing |= kAdrenoMissingVotes;
		}

		if (!coresHalt(bus, cut)) {
			cut->missing |= kAdrenoMissingCores;
		}
		bus.write(kAdrenoBlockGPU, kGPUBusHalt, kGPUHaltClients);
		if (!answers(bus, kAdrenoBlockGPU, kGPUBusHalted, kGPUHaltClients, kAdrenoHaltWait, &cut->clientsTime)) {
			cut->missing |= kAdrenoMissingClients;
		}
		bus.write(kAdrenoBlockGPU, kGPUBusHalt, kGPUHaltRequests);
		if (!answers(bus, kAdrenoBlockGPU, kGPUBusHalted, kGPUHaltRequests, kAdrenoHaltWait, &cut->requestsTime)) {
			cut->missing |= kAdrenoMissingRequests;
		}
		if (coresWrite(bus, kGPUCoresReset, 1)) {
			bus.delay(kAdrenoResetWait);
		}
	}

	static bool
	branchWait(Bus &bus, uint32_t block, uint32_t offset)
	{
		uint32_t value = 0;
		for (uint32_t t = 0; t < 1000; t++) {
			value = bus.read(block, offset);
			if (!(value & kBranchOff) || (value & kBranchState) == kBranchStateOn) {
				return true;
			}
			bus.delay(1);
		}

		return (value & kBranchHardware) != 0;
	}

	uint32_t bankOffset(uint32_t bank, uint32_t offset) const { return fBankBase + bank * fPage + offset; }
	uint32_t
	bankRead(Bus &bus, uint32_t bank, uint32_t offset) const
	{
		return bus.read(kAdrenoBlockSMMU, bankOffset(bank, offset));
	}
	void
	bankWrite(Bus &bus, uint32_t bank, uint32_t offset, uint32_t value) const
	{
		bus.write(kAdrenoBlockSMMU, bankOffset(bank, offset), value);
	}
	void
	bankWrite64(Bus &bus, uint32_t bank, uint32_t offset, uint64_t value) const
	{
		bus.write64(kAdrenoBlockSMMU, bankOffset(bank, offset), value);
	}

	static uint32_t half(uint32_t space) { return space == kAdrenoSpaceDriver ? kBankUpper : kBankLower; }

	uint64_t
	entry(uint32_t space) const
	{
		return fTables[space] == 0 || space != kAdrenoSpaceGMU ? fTables[space] :
		    fTables[space] | (uint64_t)kAdrenoBankGMU << 48;
	}

	uint32_t
	tables(uint32_t bank) const
	{
		uint64_t lower = fTables[bank == kAdrenoBankGMU ? kAdrenoSpaceGMU : kAdrenoSpaceClient];
		uint64_t upper = bank == kAdrenoBankGMU ? 0 : fTables[kAdrenoSpaceDriver];
		return kBankTablesValue | (lower == 0 ? (uint32_t)kBankLowerOff : 0) |
		    (upper == 0 ? (uint32_t)kBankUpperOff : 0);
	}

	static bool
	routeFault(Bus &bus, uint32_t group)
	{
		bus.write(kAdrenoBlockSMMU, kSMMURoute + 4 * group, kSMMURouteFault);
		if ((bus.read(kAdrenoBlockSMMU, kSMMURoute + 4 * group) & kSMMURouteMask) == kSMMURouteFault) {
			return true;
		}
		bus.write(kAdrenoBlockSMMU, kSMMUMatch + 4 * group, 0);
		return (bus.read(kAdrenoBlockSMMU, kSMMUMatch + 4 * group) & kSMMUMatchValid) == 0;
	}

	void
	note(PIEGfxAdrenoRegister kind, uint32_t index, uint32_t wrote, uint32_t read, bool failed)
	{
		if (fLook.noteCount == kAdrenoNotes) {
			fLook.notesLost++;
			return;
		}
		fLook.notes[fLook.noteCount++] = { (uint8_t)kind, (uint8_t)index, failed, wrote, read };
	}

	bool
	routeBank(Bus &bus, uint32_t group, uint32_t stream, uint32_t mask, uint32_t bank)
	{
		uint32_t match = kSMMUMatchValid | mask << 16 | stream, route = kSMMURouteTranslate | bank;
		bus.write(kAdrenoBlockSMMU, kSMMURoute + 4 * group, route);
		uint32_t before = bus.read(kAdrenoBlockSMMU, kSMMURoute + 4 * group);
		bus.write(kAdrenoBlockSMMU, kSMMUMatch + 4 * group, match);
		uint32_t matched = bus.read(kAdrenoBlockSMMU, kSMMUMatch + 4 * group);
		uint32_t routed = bus.read(kAdrenoBlockSMMU, kSMMURoute + 4 * group);
		bool matchFine = matched == match, routeFine = (routed & (kSMMURouteMask | 0xFFU)) == route;
		if (before != routed) {
			note(kAdrenoNoteRoute, group, route, before, false);
		}
		note(kAdrenoNoteRoute, group, route, routed, !routeFine);
		note(kAdrenoNoteMatch, group, match, matched, !matchFine);
		return matchFine && routeFine;
	}

	void
	noteBank(Bus &bus, uint32_t bank, uint32_t control)
	{
		note(kAdrenoNoteBankKind, bank, kSMMUBankStage1,
		    bus.read(kAdrenoBlockSMMU, fPage + kSMMUBankKind + 4 * bank), false);
		note(kAdrenoNoteBankWidth, bank, kSMMUBank64Bit,
		    bus.read(kAdrenoBlockSMMU, fPage + kSMMUBankWidth + 4 * bank), false);
		note(kAdrenoNoteBankTables, bank, tables(bank), bankRead(bus, bank, kBankTables), false);
		note(kAdrenoNoteBankControl, bank, control, bankRead(bus, bank, kBankControl), false);
	}

	void
	readFirst(Bus &bus, uint32_t id0, uint32_t id1)
	{
		fLook.id0 = id0;
		fLook.id1 = id1;
		fLook.id7 = bus.read(kAdrenoBlockSMMU, kSMMUID7);
		fLook.control = bus.read(kAdrenoBlockSMMU, kSMMUControl);
		fLook.auxiliary = bus.read(kAdrenoBlockSMMU, kSMMUAuxiliary);
		fLook.fault = bus.read(kAdrenoBlockSMMU, kSMMUFaultStatus);
		fLook.groups = fGroups;
		for (uint32_t i = 0; i < fGroups; i++) {
			fLook.match[i] = bus.read(kAdrenoBlockSMMU, kSMMUMatch + 4 * i);
			fLook.route[i] = bus.read(kAdrenoBlockSMMU, kSMMURoute + 4 * i);
		}
		fLook.valid = true;
	}

	uint32_t
	translationOn(Bus &bus)
	{
		uint32_t id0 = bus.read(kAdrenoBlockSMMU, kSMMUID0), id1 = bus.read(kAdrenoBlockSMMU, kSMMUID1);
		uint32_t shift = id1 >> 31 ? 16 : 12;
		uint32_t halfway = 1U << (((id1 >> 28) & 7) + 1 + shift);
		uint32_t banks = id1 & 0xFF, groups = id0 & 0xFF;
		if (id0 == UINT32_MAX || groups < kAdrenoBankCount || groups > kAdrenoLookGroups || banks < kAdrenoBankCount ||
		    halfway >= kAdrenoSMMUSize || (banks << shift) > kAdrenoSMMUSize - halfway) {
			return kAdrenoStepSMMULayout;
		}
		fBanks = banks;
		fGroups = groups;
		fPage = 1U << shift;
		fBankBase = halfway;
		readFirst(bus, id0, id1);

		bus.write(kAdrenoBlockSMMU, kSMMUFaultStatus, bus.read(kAdrenoBlockSMMU, kSMMUFaultStatus));
		for (uint32_t i = 0; i < fGroups; i++) {
			if (!routeFault(bus, i)) {
				note(kAdrenoNoteRoute, i, kSMMURouteFault,
				    bus.read(kAdrenoBlockSMMU, kSMMURoute + 4 * i), true);
				note(kAdrenoNoteMatch, i, 0, bus.read(kAdrenoBlockSMMU, kSMMUMatch + 4 * i), true);
				return kAdrenoStepSMMUStreams;
			}
			bus.write(kAdrenoBlockSMMU, kSMMUMatch + 4 * i, 0);
		}
		uint32_t locked = ((bus.read(kAdrenoBlockSMMU, kSMMUID7) >> 4) & 0xF) >= 2 ? (uint32_t)kSMMUAuxLocked : 0;
		set(bus, kAdrenoBlockSMMU, kSMMUAuxiliary, locked, kSMMUAuxUnmatched);
		for (uint32_t bank = 0; bank < fBanks; bank++) {
			bankWrite(bus, bank, kBankControl, 0);
			bankWrite(bus, bank, kBankFault, kBankFaultBits);
			bankWrite(bus, bank, kBankAuxiliary, bankRead(bus, bank, kBankAuxiliary) & ~(uint32_t)kBankPrefetch);
		}
		for (uint32_t bank = 0; bank < kAdrenoBankCount; bank++) {
			uint32_t lower = bank == kAdrenoBankGMU ? kAdrenoSpaceGMU : kAdrenoSpaceClient;
			bus.write(kAdrenoBlockSMMU, fPage + kSMMUBankWidth + 4 * bank, kSMMUBank64Bit);
			bus.write(kAdrenoBlockSMMU, fPage + kSMMUBankKind + 4 * bank, kSMMUBankStage1);
			bankWrite(bus, bank, kBankTables2, kBankTables2Value);
			bankWrite(bus, bank, kBankTables, tables(bank));
			bankWrite64(bus, bank, kBankLower, entry(lower));
			bankWrite64(bus, bank, kBankUpper, bank == kAdrenoBankGPU ? entry(kAdrenoSpaceDriver) : 0);
			bankWrite(bus, bank, kBankAttributes, kBankAttributesValue);
			bankWrite(bus, bank, kBankAttributes + 4, 0);
			uint32_t control = kBankTranslate | kBankRemap | kBankAccessFlag | kBankFaultReport |
			    kBankFaultInterrupt | kBankPrivateASID |
			    (bank == kAdrenoBankGPU ? (uint32_t)kBankHitUnderFault : 0);
			bankWrite(bus, bank, kBankControl, control);
			noteBank(bus, bank, control);
		}
		bool gpu = routeBank(bus, 0, kAdrenoStreamGPU, kAdrenoStreamGPUMask, kAdrenoBankGPU);
		bool gmu = routeBank(bus, 1, kAdrenoStreamGMU, kAdrenoStreamGMUMask, kAdrenoBankGMU);
		if (!gpu || !gmu) {
			return kAdrenoStepSMMUStreams;
		}
		bus.write(kAdrenoBlockSMMU, kSMMUInvalidateHypervisor, 0);
		uint32_t step = flush(bus);
		if (step != kAdrenoDone) {
			return step;
		}

		uint32_t before = bus.read(kAdrenoBlockSMMU, kSMMUControl);
		uint32_t wanted = (before & ~(uint32_t)kSMMUBroadcast) | kSMMUPrivate | kSMMUFaultReport |
		    kSMMUFaultInterrupt | kSMMUConfigReport | kSMMUConfigInterrupt | kSMMUUnmatchedFault;
		bus.write(kAdrenoBlockSMMU, kSMMUControl, wanted);
		uint32_t now = bus.read(kAdrenoBlockSMMU, kSMMUControl);
		note(kAdrenoNoteControl, 0, wanted, now, !(now & kSMMUUnmatchedFault));
		if (now & kSMMUUnmatchedFault) {
			wanted &= ~(uint32_t)kSMMUClientsOff;
			bus.write(kAdrenoBlockSMMU, kSMMUControl, wanted);
			now = bus.read(kAdrenoBlockSMMU, kSMMUControl);
			bool fine = (now & (kSMMUClientsOff | kSMMUUnmatchedFault)) == kSMMUUnmatchedFault;
			note(kAdrenoNoteControl, 0, wanted, now, !fine);
			if (fine) {
				return kAdrenoDone;
			}
		}
		return kAdrenoStepSMMUStreams;
	}
};

enum {
	kAdrenoDatabaseBase = 0x80860000,
	kAdrenoDatabaseSize = 0x20000,
	kAdrenoDatabaseMagic = 0x0C0330DB,
	kAdrenoDatabaseKinds = 8,
	kAdrenoDatabaseHeader = 8 + kAdrenoDatabaseKinds * 16 + 8,
	kAdrenoDatabaseEntry = 24,
	kAdrenoDatabaseData = 256,
};

struct PIEGfxAdrenoResource {
	uint32_t address, data, dataSize;
};

template <class Reader>
static inline bool
piegfxAdrenoFindResource(Reader read, const char *name, PIEGfxAdrenoResource *resource)
{
	uint32_t want[2] = {};
	for (uint32_t i = 0; i < 8 && name[i] != 0; i++) {
		want[i / 4] |= (uint32_t)(uint8_t)name[i] << 8 * (i % 4);
	}
	if (read(4) != kAdrenoDatabaseMagic) {
		return false;
	}
	for (uint32_t kind = 0; kind < kAdrenoDatabaseKinds; kind++) {
		uint32_t first = read(8 + 16 * kind), second = read(12 + 16 * kind);
		if ((first & 0xFFFF) == 0) {
			break;
		}
		uint32_t at = kAdrenoDatabaseHeader + (first >> 16), count = second >> 16;
		if ((at & 3) != 0) {
			continue;
		}
		for (uint32_t i = 0; i < count && at + kAdrenoDatabaseEntry <= kAdrenoDatabaseSize;
		    i++, at += kAdrenoDatabaseEntry) {
			if (read(at) != want[0] || read(at + 4) != want[1]) {
				continue;
			}
			uint32_t place = read(at + 20);
			resource->address = read(at + 16);
			resource->dataSize = place & 0xFFFF;
			resource->data = kAdrenoDatabaseHeader + (second & 0xFFFF) + (place >> 16);
			return resource->address != 0 && resource->dataSize <= kAdrenoDatabaseData &&
			    resource->data <= kAdrenoDatabaseSize - kAdrenoDatabaseData;
		}
	}
	return false;
}

enum {
	kAdrenoZapID = 13,
	kAdrenoZapMaximum = 64 * 1024,
	kAdrenoZapHeader = 52,
	kAdrenoZapEntry = 32,
	kAdrenoZapEntries = 8,
	kAdrenoZapHashes = 2U << 24,
	kAdrenoZapKind = 7U << 24,
	kAdrenoZapMovable = 1U << 27,
};
#define kAdrenoZapBase  0x8681A000ULL
#define kAdrenoZapSize  0x2000ULL

struct PIEGfxAdrenoZapSegment {
	uint32_t file, fileSize, memory, memorySize;
};

struct PIEGfxAdrenoZap {
	uint32_t headerSize;
	uint32_t hashes, hashesSize;
	uint32_t memorySize;
	uint32_t count;
	PIEGfxAdrenoZapSegment segments[kAdrenoZapEntries];
};

static inline uint32_t
piegfxAdrenoWord(const uint8_t *data, uint32_t offset)
{
	return (uint32_t)data[offset] | (uint32_t)data[offset + 1] << 8 | (uint32_t)data[offset + 2] << 16 |
	    (uint32_t)data[offset + 3] << 24;
}

static inline bool
piegfxAdrenoZapParse(const uint8_t *data, uint32_t length, PIEGfxAdrenoZap *zap)
{
	*zap = {};
	if (length < kAdrenoZapHeader || length > kAdrenoZapMaximum ||
	    piegfxAdrenoWord(data, 0) != 0x464C457F || data[4] != 1 || data[5] != 1) {
		return false;
	}
	uint32_t table = piegfxAdrenoWord(data, 28);
	uint32_t entrySize = piegfxAdrenoWord(data, 40) >> 16, count = piegfxAdrenoWord(data, 44) & 0xFFFF;
	if (entrySize != kAdrenoZapEntry || count < 3 || count > kAdrenoZapEntries ||
	    table < kAdrenoZapHeader || table > length || count * kAdrenoZapEntry > length - table) {
		return false;
	}
	uint32_t lowest = UINT32_MAX, highest = 0;
	for (uint32_t i = 0; i < count; i++) {
		uint32_t at = table + i * kAdrenoZapEntry;
		uint32_t kind = piegfxAdrenoWord(data, at), file = piegfxAdrenoWord(data, at + 4);
		uint32_t address = piegfxAdrenoWord(data, at + 12), fileSize = piegfxAdrenoWord(data, at + 16);
		uint32_t memorySize = piegfxAdrenoWord(data, at + 20), flags = piegfxAdrenoWord(data, at + 24);
		if (file > length || fileSize > length - file) {
			return false;
		}
		if (i == 0) {
			if (file != 0 || kind == 1 || fileSize < table + count * kAdrenoZapEntry) {
				return false;
			}
			zap->headerSize = fileSize;
		} else if ((flags & kAdrenoZapKind) == kAdrenoZapHashes) {
			if (zap->hashesSize != 0 || fileSize == 0) {
				return false;
			}
			zap->hashes = file;
			zap->hashesSize = fileSize;
		} else if (kind == 1 && memorySize != 0) {
			if (!(flags & kAdrenoZapMovable) || (address & 4095) != 0 || fileSize > memorySize ||
			    memorySize > kAdrenoZapSize || address > UINT32_MAX - kAdrenoZapSize) {
				return false;
			}
			zap->segments[zap->count++] = { file, fileSize, address, memorySize };
			lowest = address < lowest ? address : lowest;
			highest = address + memorySize > highest ? address + memorySize : highest;
		}
	}
	if (zap->hashesSize == 0 || zap->count == 0 || highest - lowest > kAdrenoZapSize) {
		return false;
	}
	zap->memorySize = (highest - lowest + 4095) & ~4095U;
	for (uint32_t i = 0; i < zap->count; i++) {
		zap->segments[i].memory -= lowest;
	}
	return zap->memorySize <= kAdrenoZapSize;
}

enum {
	kAdrenoSecureInitImage = 0x0201,
	kAdrenoSecureMemory = 0x0202,
	kAdrenoSecureStart = 0x0205,
	kAdrenoSecureSupported = 0x0207,
	kAdrenoSecureAvailable = 0x0601,
	kAdrenoSecureAperture = 0x0C1B,
	kAdrenoSecureInterrupted = 1,
	kAdrenoSecureBusy = -12,
};

static inline uint64_t
piegfxAdrenoSecureCall(uint32_t function)
{
	return 0x42000000ULL | function;
}

#endif

/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */
#ifndef PIEGFX_MEDIA_CORE_H
#define PIEGFX_MEDIA_CORE_H

#include <stdint.h>

/* Power, page tables, start and stop of the RK3566's VDPU121. Callers
 * serialize all calls. Register offsets count from the start of the block:
 * the decoder at 0x400, its MMU at 0x800.
 */
namespace piemedia {
enum Error { Success, Busy, NotReady, Dead };
enum {
	WindowOffset = 0x400, DecoderBytes = 0x400, MMUOffset = 0x800, MMUBytes = 0x40, BlockBytes = 0x840,
	StartOffset = 0xe4, StartBit = 1, InterruptOffset = 0xdc, InterruptBit = 1, TimeoutBit = 1 << 13,
	MMUDirectory = 0x800, MMUStatus = 0x804, MMUCommand = 0x808, MMUFaultAddress = 0x80c, MMURawStatus = 0x814,
	MMUClear = 0x818, MMUMask = 0x81c, MMUInterrupt = 0x820, MMUGating = 0x824,
	StatusPaging = 1, StatusFault = 2, StatusStall = 4, StatusIdle = 8, StatusReplayEmpty = 0x10, StatusFaultWrite = 0x20,
	CommandEnable = 0, CommandDisable = 1, CommandStall = 2, CommandResume = 3, CommandZap = 4, CommandReset = 6,
	Interrupts = 3, GatingOff = (int)0x80000000,
	ClockSelect = 0x1a8, ClockGate = 0x358, SoftReset = 0x444,
	GateBits = 0x3f, GateClosed = 0x33, ResetBits = 0xc00, ClockMask = 0xf9f, ClockValue = 0x103,
	MMUWaitUS = 1000, IdleWaitUS = 2000, PowerTries = 3,
};

/* What the kernel does with the power domain. Drop gives a reference of an idle block back. Cut makes the bus idle and
 * turns the power off, also while the block works. It answers InUse when another client holds the domain. */
enum Domain { On, Drop, Cut };
enum Answer { Done, InUse, Failed };

struct IO {
	void *context;
	uint32_t (*read)(void *, uint32_t offset);
	void (*write)(void *, uint32_t offset, uint32_t value);
	void (*delay)(void *, uint32_t microseconds);
	Answer (*domain)(void *, Domain action);
	/* 0 for success. */
	int (*clock)(void *, uint32_t offset, uint32_t mask, uint32_t value);
};

struct Fault { uint32_t address; bool write; };

class Core {
	IO io;
	uint32_t directory;
	uint32_t picture;
	bool power, run, ended, dead, sleep;

	uint32_t read(uint32_t offset) const { return io.read(io.context, offset); }
	void write(uint32_t offset, uint32_t value) { io.write(io.context, offset, value); }

	bool poll(uint32_t offset, uint32_t mask, uint32_t value, uint32_t limit)
	{
		for (uint32_t waited = 0;; waited += 10) {
			if ((read(offset) & mask) == value) {
				return true;
			}
			if (waited >= limit) {
				return false;
			}
			io.delay(io.context, 10);
		}
	}

	/* For an idle decoder only. Leaves the MMU without paging, or false. */
	bool pagingOff(void)
	{
		write(MMUMask, 0);
		if (read(MMUStatus) & StatusPaging) {
			write(MMUCommand, CommandStall);
			bool stalled = poll(MMUStatus, StatusStall | StatusFault, StatusStall, MMUWaitUS);
			if (stalled) {
				write(MMUCommand, CommandDisable);
				poll(MMUStatus, StatusPaging, 0, MMUWaitUS);
				write(MMUCommand, CommandResume);
				poll(MMUStatus, StatusStall, 0, MMUWaitUS);
			}
		}
		if (read(MMUStatus) & (StatusPaging | StatusFault | StatusStall)) {
			write(MMUCommand, CommandReset);
		}
		return poll(MMUStatus, StatusPaging | StatusFault | StatusStall, 0, MMUWaitUS);
	}

	bool pagingOn(uint32_t next)
	{
		write(MMUDirectory, next);
		if (read(MMUDirectory) != next) {
			return false;
		}
		write(MMUCommand, CommandZap);
		write(MMUClear, Interrupts);
		write(MMUGating, read(MMUGating) | (uint32_t)GatingOff);
		write(MMUCommand, CommandEnable);
		if (!poll(MMUStatus, StatusPaging | StatusFault | StatusStall, StatusPaging, MMUWaitUS)) {
			return false;
		}
		write(MMUMask, Interrupts);
		return true;
	}

	Error lost(void)
	{
		dead = true;
		return Dead;
	}

	void off(bool closed)
	{
		power = run = ended = false;
		directory = 0;
		if (closed) {
			io.clock(io.context, ClockGate, GateClosed, GateClosed);
		}
	}

	/* The way out for a decoder that may still work. The clocks, the page tables and the MMU stay as they are until the
	 * kernel has made the bus idle and turned the power off. */
	Error cut(void)
	{
		if (io.domain(io.context, Cut) != Done) {
			return lost();
		}
		off(true);
		return Success;
	}

public:
	uint32_t stops;

	explicit Core(IO operations) : io(operations), directory(0), picture(0), power(false), run(false),
	    ended(false), dead(false), sleep(false),
	    stops(0) {}

	bool powered(void) const { return power; }
	bool running(void) const { return run; }
	bool isDead(void) const { return dead; }
	bool suspended(void) const { return sleep; }
	/* The number of the picture that runs or ran last. */
	uint32_t pictures(void) const { return picture; }
	uint32_t activeDirectory(void) const { return power ? directory : 0; }

	Error powerOn(void)
	{
		if (dead) {
			return Dead;
		}
		if (sleep) {
			return Busy;
		}
		if (power) {
			return Success;
		}
		/* The block is in reset before it gets a clock, so nothing that ran before goes on. */
		if (io.clock(io.context, SoftReset, ResetBits, ResetBits) != 0) {
			return NotReady;
		}
		Answer answer = Failed;
		for (int i = 0; i < PowerTries && answer != Done; i++) {
			if (io.clock(io.context, ClockSelect, ClockMask, ClockValue) != 0 ||
			    io.clock(io.context, ClockGate, GateBits, 0) != 0) {
				break;
			}
			answer = io.domain(io.context, On);
		}
		if (answer != Done) {
			io.clock(io.context, ClockGate, GateClosed, GateClosed);
			return NotReady;
		}
		power = true;
		run = ended = false;
		directory = 0;
		io.delay(io.context, 10);
		if (io.clock(io.context, SoftReset, ResetBits, 0) != 0) {
			return cut() == Success ? NotReady : Dead;
		}
		io.delay(io.context, 10);
		return Success;
	}

	Error activate(uint32_t next)
	{
		if (dead) {
			return Dead;
		}
		if (run) {
			return Busy;
		}
		Error error = powerOn();
		if (error != Success) {
			return error;
		}
		if (directory == next) {
			write(MMUCommand, CommandZap);
			return Success;
		}
		directory = 0;
		if (!pagingOff() || !pagingOn(next)) {
			return cut() == Success ? NotReady : Dead;
		}
		directory = next;
		return Success;
	}

	/* After page table entries went away. */
	void zap(uint32_t changed)
	{
		if (power && directory != 0 && (changed == 0 || changed == directory)) {
			write(MMUCommand, CommandZap);
		}
	}

	bool readAllowed(uint32_t offset, uint32_t count) const
	{
		return offset % 4 == 0 && count != 0 && offset < DecoderBytes + MMUBytes &&
		    count <= (DecoderBytes + MMUBytes - offset) / 4;
	}

	static bool writeAllowed(uint32_t offset) { return offset % 4 == 0 && offset < DecoderBytes; }

	uint32_t readRegister(uint32_t offset) const { return read(WindowOffset + offset); }

	/* Setting the start bit starts a picture. What is left of the interrupts of the picture before goes first, so every
	 * cause after the start is one of the new picture. Busy when a cause stays or a picture runs. */
	Error writeRegister(uint32_t offset, uint32_t value)
	{
		if (offset == StartOffset && (value & StartBit)) {
			if (run) {
				return Busy;
			}
			write(WindowOffset + InterruptOffset, 0);
			write(MMUClear, Interrupts);
			if ((read(WindowOffset + InterruptOffset) & InterruptBit) || (read(MMUInterrupt) & Interrupts)) {
				return Busy;
			}
			run = true;
			ended = false;
			picture++;
		}
		write(WindowOffset + offset, value);
		return Success;
	}

	/* Called for an interrupt of the decoder. False when it has another cause or belongs to a picture that was stopped.
	 * The decoder's own timeout does not end the picture: only stop gets the decoder back. */
	bool takeInterrupt(void)
	{
		if (!power || dead || !run) {
			return false;
		}
		uint32_t cause = read(WindowOffset + InterruptOffset);
		if ((cause & InterruptBit) == 0) {
			return false;
		}
		ended = (cause & TimeoutBit) == 0;
		return true;
	}

	/* Called for an interrupt of the MMU. The decoder keeps waiting on the page
	 * until stop. */
	bool takeFault(Fault *fault)
	{
		if (!power || dead || !run || (read(MMUInterrupt) & Interrupts) == 0) {
			return false;
		}
		uint32_t status = read(MMUStatus);
		fault->address = read(MMUFaultAddress);
		fault->write = (status & StatusFaultWrite) != 0;
		write(MMUMask, 0);
		return true;
	}

	/* Called when the client has handled the decoder's interrupt. */
	Error settle(void)
	{
		if (dead) {
			return Dead;
		}
		if (!power || !run) {
			return Success;
		}
		if (!ended) {
			return Busy;
		}
		if (read(WindowOffset + StartOffset) & StartBit) {
			write(WindowOffset + StartOffset, read(WindowOffset + StartOffset) & ~(uint32_t)StartBit);
		}
		if ((read(MMUStatus) & StatusFault) != 0 ||
		    !poll(MMUStatus, StatusIdle | StatusReplayEmpty, StatusIdle | StatusReplayEmpty, IdleWaitUS)) {
			return Busy;
		}
		run = ended = false;
		return Success;
	}

	Error stop(void)
	{
		if (dead) {
			return Dead;
		}
		if (!power) {
			return Success;
		}
		if (!run) {
			return powerOff();
		}
		stops++;
		return cut();
	}

	/* For an idle decoder. Another holder of the domain keeps the power and the clocks. */
	Error powerOff(void)
	{
		if (dead) {
			return Dead;
		}
		if (run) {
			return Busy;
		}
		if (!power) {
			return Success;
		}
		Answer answer = io.domain(io.context, Cut);
		if (answer == InUse) {
			if (!pagingOff() || io.domain(io.context, Drop) != Done) {
				return lost();
			}
			off(false);
			return Success;
		}
		if (answer != Done) {
			return lost();
		}
		off(true);
		return Success;
	}

	/* Whether memory mapped in the directory, 0 for all, has no user left. */
	bool released(uint32_t mapped) const
	{
		if (dead) {
			return false;
		}
		return !power || !run || (mapped != 0 && mapped != directory);
	}

	void suspend(void) { sleep = true; }
	void resume(void) { sleep = false; }
};
}
#endif

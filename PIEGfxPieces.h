/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright (c) 2026 The Blueberry Pie OS Authors
 */

#ifndef _PIEGFX_PIECES_H_
#define _PIEGFX_PIECES_H_

static const uint64_t kLargestPiece = 256ULL * 1024ULL;
static const uint64_t kPieceFirstWait = 1000000000ULL;
static const uint64_t kPieceLongestWait = 128ULL * 1000000000ULL;

struct PIEGfxPieceSize {
	uint64_t smaller;
	uint64_t wait;
	uint64_t retry;

	uint64_t largest(void) const
	{
		return kLargestPiece >> smaller;
	}

	uint64_t begin(uint64_t length, uint64_t now) const
	{
		uint64_t size = largest();
		return smaller != 0 && now >= retry && length >= size * 2 ? size * 2 : size;
	}

	void end(uint64_t began, uint64_t size, bool refused, uint64_t now)
	{
		if (refused) {
			if (wait < kPieceFirstWait) {
				wait = kPieceFirstWait;
			} else if (began > largest() && wait < kPieceLongestWait) {
				wait *= 2;
			}
			if (size < largest() || began > largest()) {
				retry = now + wait;
			}
		} else if (began > largest()) {
			retry = now;
			if (size == kLargestPiece) {
				wait /= 2;
			}
		}
		smaller = 0;
		while (largest() > size) {
			smaller++;
		}
	}
};

#endif

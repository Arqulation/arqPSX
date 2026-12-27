/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// What the board does is from MAME's notes (src/mame/namco/namcos12_cdxa.cpp, by windyfairy)
#include "cdxa.h"

#include "arcade/atapi.h"
#include "arcade/sets.h"
#include "psx.h"
#include "sh7014.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { OWN = 0x40000, SMALL = 0x10000, WINDOW = 0x10000, RING = 4096 };
enum { SLICE = 2048 };          // the CPU's cycles between two looks at the board
enum { FADE = 1024 };           // samples from full sound to none, when it's muted
enum { RATE_UP = 6, RATE_DOWN = 7 };  // 37800 Hz as against the SPU's 44100

struct Cdxa {
	struct Sh7014 chip;
	struct Atapi drive;
	int64_t at;                 // the CPU's cycle at the chip's cycle 0
	uint8_t own[OWN], small[SMALL];  // the chip's memory, of which the game sees 64 KB; and what it reads of the answers
	bool runs, readsSmall, asks;
	uint8_t volumeAt, volumeWhich;
	uint16_t volumes[4];
	uint8_t bytes[4], byteCount;
	int16_t ring[RING][2];      // the sound that's made and not yet taken
	uint32_t made, taken, part;
	int32_t fade;
	// Not in the state:
	struct Sh7014Bus bus;
	bool log;
};

// (the chip's calls have no argument for whose they are: the one board there is)
static struct Cdxa* board;
static struct Psx* owner;

static int64_t chipNow(const struct Cdxa* x) {
	return x->at + x->chip.clock * 147 / 64;  // (14.7456 MHz)
}

static uint16_t chipRead(uint32_t a) {
	struct Cdxa* const x = board;
	if (a >= 0x400000 && a < 0x400000 + SMALL) return (uint16_t) (x->small[a & 0xFFFE] << 8 | x->small[(a & 0xFFFE) + 1]);
	if (a >= 0xC00000 && a < 0xC20000) return atapiRead(&x->drive, chipNow(x), a >> 14 & 7, false);
	if (a == 0x41C000 || a == 0x41C002) return x->asks ? 0 : 0x800;  // (whether it may ask the game for its attention)
	if (x->log) fprintf(stderr, "cdxa: the chip reads %08x at %08x\n", a, x->chip.pc);
	return 0;
}
static void chipWrite(uint32_t a, uint16_t v, uint16_t mask) {
	struct Cdxa* const x = board;
	if (a >= 0x400000 && a < 0x400000 + SMALL) {
		if (mask & 0xFF00) x->small[a & 0xFFFE] = (uint8_t) (v >> 8);
		if (mask & 0xFF) x->small[(a & 0xFFFE) + 1] = (uint8_t) v;
	} else if (a >= 0xC00000 && a < 0xC20000) {
		atapiWrite(&x->drive, chipNow(x), a >> 14 & 7, false, v);
	} else if (a >= 0x41601C && a < 0x416020) {
		if (!x->asks) psxIrq(owner, IRQ_LIGHTPEN);
		x->asks = true;
	} else if (x->log && (a & ~3u) != 0x41C000) {
		fprintf(stderr, "cdxa: the chip writes %08x = %04x at %08x\n", a, v, x->chip.pc);
	}
}
static void chipSent(uint8_t v) {  // the sound: left and right, the lower byte first
	struct Cdxa* const x = board;
	x->bytes[x->byteCount++ & 3] = v;
	if (x->byteCount < 4) return;
	x->byteCount = 0;
	bool const mute = x->chip.io[0x391] & 0x40;
	if (mute && x->fade > 0) x->fade--;
	else if (!mute && x->fade < FADE) x->fade++;
	int16_t* const to = x->ring[x->made++ % RING];
	if (x->made - x->taken > RING) x->taken = x->made - RING;
	for (int i = 0; i < 2; i++) to[i] = (int16_t) ((int16_t) (x->bytes[2 * i] | x->bytes[2 * i + 1] << 8) * x->fade / FADE);
}

void cdxaRun(struct Psx* p, struct Cdxa* x) {
	board = x, owner = p;
	if (!x->runs) {
		x->at = p->cycles - x->chip.clock * 147 / 64;
		return;
	}
	sh7014Run(&x->chip, &x->bus, (p->cycles - x->at) * 64 / 147);
	atapiRun(&x->drive, p->cycles);
	psxSchedule(p, p->cycles + SLICE);
}

bool cdxaHas(uint32_t a) {
	return a >= 0x1F7C0000 && a < 0x1F7F8100;
}
uint16_t cdxaRead(struct Psx* p, struct Cdxa* x, uint32_t a) {
	cdxaRun(p, x);
	if (a < 0x1F7C0000 + WINDOW) {
		const uint8_t* const at = (x->readsSmall ? x->small : x->own) + (a & (WINDOW - 2));
		return (uint16_t) (at[0] << 8 | at[1]);
	}
	if (a >= 0x1F7E0000 && a < 0x1F7E0010) return atapiRead(&x->drive, p->cycles, a >> 1 & 7, false);
	if (a == 0x1F7D800A) return 0x20;  // (what's behind it, lamps or the like, is ready)
	if (x->log) fprintf(stderr, "cdxa: reads %08x at %08x\n", a, p->cpu.pc);
	return 0;
}
void cdxaWrite(struct Psx* p, struct Cdxa* x, uint32_t a, uint16_t v, uint16_t mask) {
	cdxaRun(p, x);
	if (a < 0x1F7C0000 + WINDOW) {
		uint32_t const at = a & (WINDOW - 2);
		for (int i = 0; i < 2; i++) {
			if (!(mask >> (i ? 0 : 8) & 0xFF)) continue;
			uint8_t const b = (uint8_t) (v >> (i ? 0 : 8));
			if (!x->readsSmall) x->own[at + (uint32_t) i] = b;
			x->small[at + (uint32_t) i] = b;
		}
		return;
	}
	if (a >= 0x1F7E0000 && a < 0x1F7E0010) {
		atapiWrite(&x->drive, p->cycles, a >> 1 & 7, false, v);
		return;
	}
	if (a >= 0x1F7F8000) {  // (the volume chip's data is the address: which of the four, and then how loud)
		uint8_t const data = a >> 1 & 0xFF;
		x->volumeAt ^= 1;
		if (x->volumeAt) x->volumeWhich = data & 31;
		else x->volumes[x->volumeWhich & 3] = (uint16_t) ((x->volumeWhich << 4 & 0x1C0) | (data & 0x3F));
		return;
	}
	switch (a) {
	case 0x1F7D6002:  // starts the chip
		if (v != 1) break;
		sh7014Power(&x->chip, &x->bus);
		x->at = p->cycles - x->chip.clock * 147 / 64;
		x->runs = true;
		psxSchedule(p, p->cycles + SLICE);
		break;
	case 0x1F7D601A: x->readsSmall = v != 0; break;
	case 0x1F7D601E: x->asks = false; break;
	default:
		// (the clock chip, always set for 37800 Hz, and which of the two processors has the drive)
		if (x->log && !(a >= 0x1F7D6004 && a < 0x1F7D6014)) fprintf(stderr, "cdxa: writes %08x = %04x at %08x\n", a, v, p->cpu.pc);
	}
}

static int32_t gain(uint16_t volume) {  // of 65536, in steps of half a dB down from full
	static const uint16_t steps[13] = { 65535, 61867, 58409, 55142, 52057, 49145, 46396, 43801, 41350, 39037, 36854, 34792, 32846 };
	if (!(volume & 0x40)) return 0;
	unsigned const down = volume & 0x100 ? 64 : volume & 0x80 ? 0 : ~volume & 0x3F;
	return steps[down % 12] >> down / 12;
}
void cdxaAudio(struct Cdxa* x, int16_t* samples, int n) {
	int32_t const by[2] = { gain(x->volumes[0]) * 3 / 10, gain(x->volumes[1]) * 3 / 10 };
	for (int i = 0; i < n && x->made - x->taken >= 2; i++) {
		const int16_t *const a = x->ring[x->taken % RING], *const b = x->ring[(x->taken + 1) % RING];
		for (int k = 0; k < 2; k++) {
			int32_t const v = (a[k] * (int32_t) (RATE_DOWN - x->part) + b[k] * (int32_t) x->part) / RATE_DOWN;
			int32_t const sum = samples[2 * i + k] + (int32_t) ((int64_t) v * by[k] >> 16);
			samples[2 * i + k] = (int16_t) (sum > INT16_MAX ? INT16_MAX : sum < INT16_MIN ? INT16_MIN : sum);
		}
		x->part += RATE_UP;
		if (x->part >= RATE_DOWN) x->part -= RATE_DOWN, x->taken++;
	}
}

struct Cdxa* cdxaCreate(char* problem, size_t size, bool log) {
	struct Disc* const disc = arcGame.discCount ? discOpen(arcGame.discs[0]) : NULL;
	if (!disc) {
		snprintf(problem, size, "it needs its disc image, in a folder with the set's name");
		return NULL;
	}
	struct Cdxa* const x = calloc(1, sizeof *x);
	if (!x) {
		discClose(disc);
		return NULL;
	}
	atapiInit(&x->drive, disc);
	x->drive.model = "TOSHIBA CD-ROM XM-6402B                 ";  // (the program wants a Toshiba)
	x->drive.caches = true;
	x->drive.sectorTime = CPU_HZ / (75 * 24);  // (at 24 times a CD's speed, which the program sets)
	x->log = x->drive.log = log;
	x->bus = (struct Sh7014Bus) { .ram = x->own, .ramMask = OWN - 1, .read = chipRead, .write = chipWrite, .sent = chipSent,
		.byteUp = 14745600, .byteDown = 37800 * 4, .log = log };
	return x;
}
void cdxaFree(struct Cdxa* x) {
	if (!x) return;
	discClose(x->drive.disc);
	free(x);
}
void cdxaReset(struct Cdxa* x, int64_t now) {
	x->runs = x->readsSmall = x->asks = false;
	memset(&x->chip, 0, sizeof x->chip);
	x->at = now;
	x->volumeAt = x->volumeWhich = x->byteCount = 0;
	for (int i = 0; i < 4; i++) x->volumes[i] = 0x7F;
	x->made = x->taken = x->part = 0;
	x->fade = FADE;
	memset(x->own, 0, sizeof x->own);
	memset(x->small, 0, sizeof x->small);
	atapiReset(&x->drive);
	x->drive.keptFrom = x->drive.keptTo = 0;
}
void cdxaState(struct Psx* p, struct Cdxa* x, struct SaveState* s) {
	sh7014State(&x->chip, s);
	atapiState(&x->drive, s, p->cycles);
	STATE(s, x->drive.keptFrom);
	STATE(s, x->drive.keptTo);
	if (x->drive.keptTo < 0 || x->drive.keptFrom < 0 || x->drive.keptFrom > x->drive.keptTo) x->drive.keptFrom = x->drive.keptTo = 0;
	STATE(s, x->at);
	STATE(s, x->own);
	STATE(s, x->small);
	STATE(s, x->runs);
	STATE(s, x->readsSmall);
	STATE(s, x->asks);
	STATE(s, x->volumeAt);
	STATE(s, x->volumeWhich);
	STATE(s, x->volumes);
	STATE(s, x->bytes);
	STATE(s, x->byteCount);
	STATE(s, x->ring);
	STATE(s, x->made);
	STATE(s, x->taken);
	STATE(s, x->part);
	STATE(s, x->fade);
	if (!s->load || !s->data) return;
	STATE_BOOLS(&x->runs, &x->readsSmall, &x->asks);
	sh7014Loaded(&x->chip);
	x->at = p->cycles - stateClamp(p->cycles - x->at, 0, (int64_t) 1 << 56);
	if (x->byteCount > 3) x->byteCount = 0;
	if (x->made - x->taken > RING) x->taken = x->made;
	if (x->part >= RATE_DOWN) x->part = 0;
	x->fade = (int32_t) stateClamp(x->fade, 0, FADE);
}

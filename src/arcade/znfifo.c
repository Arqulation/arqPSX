/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/znfifo.h"

#include "arcade/sets.h"
#include "psx.h"
#include "ymz280b.h"
#include "z80.h"

#include <stdlib.h>
#include <string.h>

// The memory map and the levels are as MAME's sony/zn.cpp notes them (BSD-3-Clause, see LICENSES/BSD-3-Clause-MAME.txt).

enum {
	RING = 8192, KEPT = 512, BATCH = 64, SECOND = 33868800, QUEUE = 1024,
	// So many of the Z80's clocks are a whole number of the chip's and of the CPU's cycles: 4 MHz, 16.9344 and 33.8688
	CLOCKS = 625, CHIP = 2646, CYCLES = 5292,
};

struct Queue {
	uint8_t bytes[QUEUE];
	uint16_t from, count;
};

struct ZnFifo {
	struct Z80 cpu;
	struct Ymz280b pcm;
	uint8_t ram[0x8000];
	struct Queue toSub, toMain;
	int64_t base;   // the CPU's cycle at the Z80's clock 0
	int64_t clock;  // the Z80's
	// Not in the state as they are:
	int16_t ring[RING][2];
	uint32_t made, taken;
	const uint8_t* rom;
	uint32_t romSize;
	struct Ymz280bRom samples;
};

static struct ZnFifo* the;  // (the Z80's steps have no argument for whose they are)

static void put(struct Queue* q, uint8_t v) {
	if (q->count < QUEUE) q->bytes[(q->from + q->count++) % QUEUE] = v;
}
static uint8_t take(struct Queue* q) {
	if (!q->count) return 0xFF;
	uint8_t const v = q->bytes[q->from];
	q->from = (uint16_t) ((q->from + 1) % QUEUE), q->count--;
	return v;
}
static uint8_t status(const struct Queue* q) {
	return q->count ? 2 : 0;
}

static int16_t clip(int32_t v) {
	return (int16_t) (v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

static void chipTo(struct ZnFifo* f) {
	int64_t const to = f->clock * CHIP / CLOCKS;
	int32_t out[BATCH][2];
	for (unsigned n; (n = ymz280bTo(&f->pcm, &f->samples, to, out, BATCH));) {
		for (unsigned i = 0; i < n; i++, f->made++) {
			// (0.35 of what it is alone, as the SPU's)
			for (int k = 0; k < 2; k++) f->ring[f->made & (RING - 1)][k] = clip(out[i][k] / 256 * 90 / 256);
		}
	}
}

static uint8_t memoryRead(uint16_t a) {
	return a >= 0x8000 ? the->ram[a & 0x7FFF] : a < the->romSize ? the->rom[a] : 0xFF;
}
static uint8_t portRead(uint8_t a) {
	switch (a) {
	case 0x84: case 0x85: chipTo(the); return ymz280bRead(&the->pcm, &the->samples, a & 1);
	case 0x90: return take(&the->toSub);
	case 0x91: return status(&the->toSub);
	default: return 0xFF;
	}
}
static void portWrite(uint8_t a, uint8_t v) {
	if (a == 0x84 || a == 0x85) {
		chipTo(the);
		ymz280bWrite(&the->pcm, &the->samples, a & 1, v);
	} else if (a == 0x90) {
		put(&the->toMain, v);
	}
}

#define z80 (the->cpu)
#define Z80_STEP(clocks) ((void) (the->clock += (clocks)))
#define Z80_READ(address) memoryRead(address)
#define Z80_FETCH(address) memoryRead(address)
#define Z80_WRITE(address, data) ((address) >= 0x8000 ? (void) (the->ram[(address) & 0x7FFF] = (data)) : (void) 0)
#define Z80_IN(address) portRead((uint8_t) (address))
#define Z80_OUT(address, data) portWrite((uint8_t) (address), (data))
#include "z80.inc"

void znoRun(struct ZnFifo* f, int64_t now) {
	the = f;
	int64_t const to = (now - f->base) * CLOCKS / CYCLES;
	while (f->clock < to) z80Instruction();
	chipTo(f);
	int64_t const whole = to / CLOCKS;
	if (whole > 0) {
		f->base += whole * CYCLES;
		f->clock -= whole * CLOCKS;
		ymz280bFrame(&f->pcm, whole * CHIP);
	}
}

void znoSend(struct ZnFifo* f, int64_t now, uint8_t v) {
	znoRun(f, now);
	put(&f->toSub, v);
}
uint8_t znoTake(struct ZnFifo* f, int64_t now) {
	znoRun(f, now);
	return take(&f->toMain);
}
uint8_t znoStatus(struct ZnFifo* f, int64_t now) {
	znoRun(f, now);
	return status(&f->toMain);
}

void znoMix(struct ZnFifo* f, int64_t now, int16_t* samples, int n) {
	znoRun(f, now);
	// (it keeps no more than a few samples behind the SPU's; two of its to one of theirs)
	uint32_t const most = (uint32_t) n * 2 + 40;
	if (f->made - f->taken > most) f->taken = f->made - most + 32;
	for (int i = 0; i < n * 2 && f->made - f->taken >= 2; i += 2, f->taken += 2) {
		for (int k = 0; k < 2; k++) {
			samples[i + k] = clip(samples[i + k] + (f->ring[f->taken & (RING - 1)][k] + f->ring[(f->taken + 1) & (RING - 1)][k]) / 2);
		}
	}
}

void znoReset(struct ZnFifo* f, int64_t now) {
	the = f;
	z80Power(MOSFET_NMOS);
	ymz280bPower(&f->pcm);
	memset(f->ram, 0, sizeof f->ram);
	memset(&f->toSub, 0, sizeof f->toSub);
	memset(&f->toMain, 0, sizeof f->toMain);
	f->base = now, f->clock = 0;
	f->made = f->taken = 0;
}

struct ZnFifo* znoCreate(int64_t now) {
	const struct ArcMemory *program = arcMemory("audiocpu"), *voices = arcMemory("ymz280b");
	if (!program || program->size < 0x8000 || !voices) return NULL;
	struct ZnFifo* f = calloc(1, sizeof *f);
	if (!f) return NULL;
	f->rom = program->data, f->romSize = program->size;
	f->samples.data = voices->data, f->samples.size = voices->size;
	znoReset(f, now);
	return f;
}
void znoDestroy(struct ZnFifo* f) {
	free(f);
}

void znoState(struct ZnFifo* f, struct SaveState* s, int64_t now) {
	struct { int16_t samples[KEPT][2]; uint32_t count; } left;
	memset(&left, 0, sizeof left);
	left.count = f->made - f->taken < KEPT ? f->made - f->taken : KEPT;
	for (uint32_t i = 0; i < left.count; i++) memcpy(left.samples[i], f->ring[(f->made - left.count + i) & (RING - 1)], 4);
	STATE(s, f->cpu);
	STATE(s, f->pcm);
	STATE(s, f->ram);
	STATE(s, f->toSub);
	STATE(s, f->toMain);
	STATE(s, f->base);
	STATE(s, f->clock);
	STATE(s, left);
	if (!s->load || !s->data) return;
	the = f;
	z80Loaded();
	ymz280bLoaded(&f->pcm);
	struct Queue* const queues[2] = { &f->toSub, &f->toMain };
	for (int i = 0; i < 2; i++) queues[i]->from %= QUEUE, queues[i]->count = queues[i]->count > QUEUE ? QUEUE : queues[i]->count;
	f->base = stateClamp(f->base, now - SECOND, now);
	f->clock = stateClamp(f->clock, 0, (now - f->base) * CLOCKS / CYCLES + 1000);
	f->taken = 0;
	f->made = left.count < KEPT ? left.count : KEPT;
	memcpy(f->ring, left.samples, sizeof left.samples);
}

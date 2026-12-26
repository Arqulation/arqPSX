/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/znqsound.h"

#include "arcade/qsoundstand.h"
#include "arcade/sets.h"
#include "psx.h"
#include "qsound.h"
#include "z80.h"

#include <stdlib.h>
#include <string.h>

// The memory map and the interrupt's rate are as MAME's sony/zn.cpp notes them (smf and others; BSD-3-Clause, see
// LICENSES/BSD-3-Clause-MAME.txt).

struct Samples {
	const uint8_t* rom;
	uint32_t size;
	uint16_t dsp[0x1000];
};
#define QSOUND_NAME(x) znQs##x
#define QSOUND_BUS const struct Samples
#define QSOUND_ROM(m, s, a) ((a) < (m)->size ? (m)->rom[(a)] : 0)
#define QSOUND_DSP_ROM(m, s, a) ((m)->dsp[(a)])
#include "qsound.inc"

enum {
	Z80_UP = 625, Z80_DOWN = 2646,          // its clocks in the CPU's cycles: 8 MHz to 33.8688
	IRQ_CLOCKS = 32000,                     // 250 a second
	SAMPLE_CLOCKS = 1664, CLOCK_PARTS = 5,  // the chip's samples: 332.8 of the Z80's clocks each
	SPU_UP = 3125, SPU_DOWN = 5733,         // and as many of them to one of the SPU's: 24038.46 Hz to 44100
	RING = 4096, KEPT = 256,
};

struct ZnQsound {
	struct Z80 cpu;
	struct Qsound chip;
	uint8_t ram[0x1000];
	int64_t base;     // the CPU's cycle at the Z80's clock 0
	int64_t clock;    // the Z80's
	int64_t irqAt;    // and when it's next interrupted
	int64_t chipAt;   // the chip's next sample, in fifths of a clock
	uint32_t part;    // how far the SPU's samples are between two of the chip's, in SPU_DOWNths
	uint8_t bank, latch;
	bool full, irq, nmi;
	// Not in the state as they are:
	int16_t ring[RING][2];
	uint32_t made, taken;
	const uint8_t* rom;
	uint32_t romSize;
	struct Samples samples;
};

static struct ZnQsound* the;  // (the Z80's steps have no argument for whose they are)

static void chipTo(struct ZnQsound* q) {
	int64_t due = (q->clock * CLOCK_PARTS - q->chipAt) / SAMPLE_CLOCKS;
	while (due > 0) {
		int16_t out[2 * 256];
		uint32_t const n = due < 256 ? (uint32_t) due : 256;
		znQsRun(&q->samples, &q->chip, out, n);
		for (uint32_t i = 0; i < n; i++) memcpy(q->ring[q->made++ & (RING - 1)], out + 2 * i, 4);
		q->chipAt += (int64_t) n * SAMPLE_CLOCKS;
		due -= n;
	}
}

static uint8_t memoryRead(uint16_t a) {
	struct ZnQsound* q = the;
	if (a < 0x8000) return a < q->romSize ? q->rom[a] : 0xFF;
	if (a < 0xC000) {
		uint32_t const at = 0x8000u + q->bank * 0x4000u + (a & 0x3FFF);
		return at < q->romSize ? q->rom[at] : 0xFF;
	}
	if (a >= 0xF000) return q->ram[a & 0xFFF];
	if (a == 0xD007) {
		chipTo(q);
		return znQsRead(&q->chip);
	}
	return 0xFF;
}
static void memoryWrite(uint16_t a, uint8_t v) {
	struct ZnQsound* q = the;
	if (a >= 0xF000) {
		q->ram[a & 0xFFF] = v;
	} else if (a >= 0xD000 && a < 0xD003) {
		chipTo(q);
		znQsWrite(&q->chip, a & 3, v);
	} else if (a == 0xD003) {
		q->bank = v & 15;
	}
}
static uint8_t portRead(uint16_t a) {
	if (a & 0xFF) return 0xFF;
	the->full = false;
	return the->latch;
}

#define z80 (the->cpu)
#define Z80_STEP(clocks) ((void) (the->clock += (clocks)))
#define Z80_READ(address) memoryRead(address)
#define Z80_FETCH(address) memoryRead(address)
#define Z80_WRITE(address, data) memoryWrite((address), (data))
#define Z80_IN(address) portRead(address)
#define Z80_OUT(address, data) ((void) (address), (void) (data))
#include "z80.inc"

void znqRun(struct ZnQsound* q, int64_t now) {
	the = q;
	int64_t const to = (now - q->base) * Z80_UP / Z80_DOWN;
	while (q->clock < to) {
		if (q->clock >= q->irqAt) {
			q->irq = true;
			q->irqAt += IRQ_CLOCKS;
		}
		if (q->nmi) {
			q->nmi = false;
			z80Nmi();
		} else if (q->irq && z80Irq(0xFF)) {
			q->irq = false;
		} else if (q->cpu.halt && !q->irq) {
			int64_t const until = q->irqAt < to ? q->irqAt : to;
			q->clock += (until - q->clock + 3) / 4 * 4;
			q->cpu.ei = 0;
		} else {
			z80Instruction();
		}
	}
	chipTo(q);
}

void znqSend(struct ZnQsound* q, int64_t now, uint8_t v) {
	znqRun(q, now);
	q->latch = v;
	if (!q->full) q->nmi = true;
	q->full = true;
}

void znqMix(struct ZnQsound* q, int64_t now, int16_t* samples, int n) {
	znqRun(q, now);
	// (it keeps no more than a few samples behind the SPU's)
	uint32_t const most = (uint32_t) n * SPU_UP / SPU_DOWN + 40;
	if (q->made - q->taken > most) q->taken = q->made - most + 32;
	for (int i = 0; i < n * 2; i += 2) {
		if (q->made - q->taken < 2) break;
		const int16_t *a = q->ring[q->taken & (RING - 1)], *b = q->ring[(q->taken + 1) & (RING - 1)];
		for (int k = 0; k < 2; k++) {
			int const sum = samples[i + k] + a[k] + (b[k] - a[k]) * (int) q->part / SPU_DOWN;
			samples[i + k] = (int16_t) (sum > 32767 ? 32767 : sum < -32768 ? -32768 : sum);
		}
		q->part += SPU_UP;
		if (q->part >= SPU_DOWN) q->part -= SPU_DOWN, q->taken++;
	}
}

void znqReset(struct ZnQsound* q, int64_t now) {
	the = q;
	z80Power(MOSFET_NMOS);
	znQsPower(&q->chip);
	memset(q->ram, 0, sizeof q->ram);
	q->base = now;
	q->clock = q->chipAt = 0;
	q->irqAt = IRQ_CLOCKS;
	q->part = q->made = q->taken = 0;
	q->bank = q->latch = 0;
	q->full = q->irq = q->nmi = false;
}

struct ZnQsound* znqCreate(int64_t now) {
	const struct ArcMemory *program = arcMemory("audiocpu"), *voices = arcMemory("qsound");
	if (!program || program->size < 0x8000 || !voices) return NULL;
	// (one maker's board has the sockets and nothing in them)
	size_t i = 1;
	while (i < 256 && program->data[i] == program->data[0]) i++;
	if (i == 256) return NULL;
	struct ZnQsound* q = calloc(1, sizeof *q);
	if (!q) return NULL;
	q->rom = program->data, q->romSize = program->size;
	q->samples.rom = voices->data, q->samples.size = voices->size;
	uint8_t* const dsp = arcChipFile("qsound", 0xD6CF5EF5, 0x6000);
	if (!dsp) qsoundStandIn(q->samples.dsp);
	for (unsigned k = 0; dsp && k < 0x1000; k++) q->samples.dsp[k] = (uint16_t) (dsp[2 * k] | dsp[2 * k + 1] << 8);
	free(dsp);
	znqReset(q, now);
	return q;
}
void znqDestroy(struct ZnQsound* q) {
	free(q);
}

void znqState(struct ZnQsound* q, struct SaveState* s, int64_t now) {
	struct { int16_t samples[KEPT][2]; uint32_t count; } left;
	memset(&left, 0, sizeof left);
	left.count = q->made - q->taken < KEPT ? q->made - q->taken : KEPT;
	for (uint32_t i = 0; i < left.count; i++) memcpy(left.samples[i], q->ring[(q->made - left.count + i) & (RING - 1)], 4);
	STATE(s, q->cpu);
	STATE(s, q->chip);
	STATE(s, q->ram);
	STATE(s, q->base);
	STATE(s, q->clock);
	STATE(s, q->irqAt);
	STATE(s, q->chipAt);
	STATE(s, q->part);
	STATE(s, q->bank);
	STATE(s, q->latch);
	STATE(s, q->full);
	STATE(s, q->irq);
	STATE(s, q->nmi);
	STATE(s, left);
	if (!s->load || !s->data) return;
	STATE_BOOLS(&q->full, &q->irq, &q->nmi);
	the = q;
	z80Loaded();
	znQsLoaded(&q->chip);
	q->bank &= 15;
	q->part %= SPU_DOWN;
	q->base = stateClamp(q->base, 0, now);
	int64_t const at = (now - q->base) * Z80_UP / Z80_DOWN;
	q->clock = stateClamp(q->clock, at - 8000000, at + 100);
	q->irqAt = stateClamp(q->irqAt, q->clock - IRQ_CLOCKS, q->clock + IRQ_CLOCKS);
	q->chipAt = stateClamp(q->chipAt, q->clock * CLOCK_PARTS - 40000000, q->clock * CLOCK_PARTS + SAMPLE_CLOCKS);
	q->taken = 0;
	q->made = left.count < KEPT ? left.count : KEPT;
	memcpy(q->ring, left.samples, sizeof left.samples);
}

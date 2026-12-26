/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/znzoom.h"

#include "arcade/sets.h"
#include "mn10200.h"
#include "psx.h"
#include "tms57002.h"
#include "zsg2.h"

#include <stdlib.h>
#include <string.h>

// The memory map and the levels are as MAME's sony/taito_zm.cpp notes them (BSD-3-Clause, see
// LICENSES/BSD-3-Clause-MAME.txt).

enum {
	CPU_UP = 15625, CPU_DOWN = 84672,       // its cycles in the PlayStation's: 6.25 MHz to 33.8688
	SAMPLE_CYCLES = ZSG2_CLOCKS / 4,        // a sample in them: 25 MHz / 768
	EFFECT_STEPS = 384,                     // and in the effects' instructions
	SPU_UP = 15625, SPU_DOWN = 21168,       // the samples in the SPU's: 32552.08 Hz to 44100
	RAM = 0x20000, EFFECT_RAM = 0x40000,
	RING = 4096, KEPT = 256,
};

struct ZnZoom {
	struct Mn10200 cpu;
	struct Zsg2 voices;
	struct Tms57002 effects;
	uint8_t ram[RAM], effectRam[EFFECT_RAM], shared[0x100];
	int64_t base;       // the PlayStation's cycle at the MN10200's clock 0
	int64_t soundAt;    // the next sample, in the MN10200's
	uint32_t part;      // how far the SPU's are between two of the ring's, in SPU_DOWNths
	uint8_t place, level[2], pins;
	// Not in the state as they are:
	int16_t ring[RING][2];
	uint32_t made, taken;
	const uint8_t* rom;
	uint32_t romSize;
	struct Zsg2Rom samples;
	bool flash;
	bool held;          // (in the state, with flash)
};

static void soundTo(struct ZnZoom* z);

static uint8_t memoryRead(struct ZnZoom* z, uint32_t a) {
	switch (a >> 20) {
	case 0x0: return a >= 0x80000 && a - 0x80000 < z->romSize ? z->rom[a - 0x80000] : 0;
	case 0x4: return a < 0x420000 ? z->ram[a & (RAM - 1)] : 0;
	case 0xC:
		if (a != 0xC00000) return 0;
		soundTo(z);
		return tms57002Read(&z->effects);
	case 0xE: return a < 0xE00100 ? z->shared[a & 0xFF] : 0;
	}
	return 0;
}
static uint16_t memoryRead16(struct ZnZoom* z, uint32_t a) {
	if (a >= 0x800000 && a < 0x800800) {
		soundTo(z);
		return zsg2Read(&z->voices, &z->samples, a >> 1 & 0x3FF);
	}
	return (uint16_t) (memoryRead(z, a) | memoryRead(z, a + 1) << 8);
}
static void emptyPin(struct ZnZoom* z);
static void memoryWrite(struct ZnZoom* z, uint32_t a, uint8_t v) {
	if (a >= 0x400000 && a < 0x420000) {
		z->ram[a & (RAM - 1)] = v;
	} else if (a >= 0xE00000 && a < 0xE00100) {
		z->shared[a & 0xFF] = v;
	} else if (a == 0xC00000) {
		soundTo(z);
		tms57002Write(&z->effects, v);
		emptyPin(z);
	}
}
static void memoryWrite16(struct ZnZoom* z, uint32_t a, uint16_t v) {
	if (a >= 0x800000 && a < 0x800800) {
		soundTo(z);
		zsg2Write(&z->voices, a >> 1 & 0x3FF, v);
		return;
	}
	memoryWrite(z, a, (uint8_t) v);
	memoryWrite(z, a + 1, (uint8_t) (v >> 8));
}
static uint8_t portRead(struct ZnZoom* z, unsigned n) {
	return n == 1 ? z->pins : 0xFF;
}
static void portWrite(struct ZnZoom* z, unsigned n, uint8_t v) {
	if (n != 1) return;
	soundTo(z);
	z->pins = v;
	tms57002LoadC(&z->effects, !(v & 2));
	tms57002LoadProgram(&z->effects, !(v & 1));
}

#define MN10200_NAME(x) znMn##x
#define MN10200_BUS struct ZnZoom
#define MN10200_READ8(m, a) memoryRead((m), (a))
#define MN10200_READ16(m, a) memoryRead16((m), (a))
#define MN10200_WRITE8(m, a, v) memoryWrite((m), (a), (v))
#define MN10200_WRITE16(m, a, v) memoryWrite16((m), (a), (v))
#define MN10200_FETCH(m, a) memoryRead((m), (a))
#define MN10200_IN(m, n) portRead((m), (n))
#define MN10200_OUT(m, n, v) portWrite((m), (n), (v))
#include "mn10200.inc"

static void emptyPin(struct ZnZoom* z) {
	bool const empty = tms57002Empty(&z->effects);
	if (empty != (z->cpu.pins >> 1 & 1)) znMnPin(&z->cpu, 1, empty);
}

static void soundTo(struct ZnZoom* z) {
	struct Tms57002Memory const memory = { z->effectRam, EFFECT_RAM };
	for (; z->soundAt + SAMPLE_CYCLES <= z->cpu.clock; z->soundAt += SAMPLE_CYCLES) {
		int32_t v[4];
		zsg2Clock(&z->voices, &z->samples, v);
		for (unsigned i = 0; i < 4; i++) tms57002In(&z->effects, i, i < 2 ? v[i] / 2 : v[i]);
		tms57002Sample(&z->effects, &memory, EFFECT_STEPS);
		emptyPin(z);
		for (unsigned i = 0; i < 2; i++) {
			z->ring[z->made & (RING - 1)][i] = (int16_t) (tms57002Out(&z->effects, 2 + i) * z->level[i] / 63);
		}
		z->made++;
	}
}

void znzRun(struct ZnZoom* z, int64_t now) {
	if (z->held) {
		z->base = now - z->cpu.clock * CPU_DOWN / CPU_UP;
		return;
	}
	int64_t const to = (now - z->base) * CPU_UP / CPU_DOWN;
	while (z->cpu.clock < to) {
		int64_t const next = z->soundAt + SAMPLE_CYCLES;
		znMnRun(&z->cpu, z, next < to ? next : to);
		soundTo(z);
	}
}

uint8_t znzRead(struct ZnZoom* z, int64_t now, uint8_t at) {
	znzRun(z, now);
	return z->shared[at];
}
void znzWrite(struct ZnZoom* z, int64_t now, uint8_t at, uint8_t v) {
	znzRun(z, now);
	z->shared[at] = v;
}
void znzAsk(struct ZnZoom* z, int64_t now) {
	znzRun(z, now);
	znMnPin(&z->cpu, 0, false);
	znMnPin(&z->cpu, 0, true);
}
void znzPlace(struct ZnZoom* z, uint8_t at) {
	z->place = at;
}
void znzLevel(struct ZnZoom* z, int64_t now, uint16_t v) {
	znzRun(z, now);
	if (z->place == 4 || z->place == 5) z->level[z->place - 4] = v & 63;
}

void znzMix(struct ZnZoom* z, int64_t now, int16_t* samples, int n) {
	znzRun(z, now);
	// (it keeps no more than a few samples behind the SPU's)
	uint32_t const most = (uint32_t) n * SPU_UP / SPU_DOWN + 40;
	if (z->made - z->taken > most) z->taken = z->made - most + 32;
	for (int i = 0; i < n * 2; i += 2) {
		if (z->made - z->taken < 3) break;
		const int16_t *a = z->ring[z->taken & (RING - 1)], *b = z->ring[(z->taken + 1) & (RING - 1)];
		for (int k = 0; k < 2; k++) {
			int const v = samples[i + k] + a[k] + (b[k] - a[k]) * (int) z->part / SPU_DOWN;
			samples[i + k] = (int16_t) (v > 32767 ? 32767 : v < -32768 ? -32768 : v);
		}
		z->part += SPU_UP;
		if (z->part >= SPU_DOWN) z->part -= SPU_DOWN, z->taken++;
	}
}

void znzReset(struct ZnZoom* z, int64_t now) {
	znMnPower(&z->cpu);
	zsg2Power(&z->voices);
	tms57002Power(&z->effects);
	memset(z->ram, 0, sizeof z->ram);
	memset(z->effectRam, 0, sizeof z->effectRam);
	memset(z->shared, 0, sizeof z->shared);
	z->base = now;
	z->soundAt = 0;
	z->part = z->made = z->taken = 0;
	z->place = z->pins = 0;
	z->level[0] = z->level[1] = 63;
	z->held = z->flash;
}

void znzHold(struct ZnZoom* z, int64_t now, bool on) {
	znzRun(z, now);
	if (z->held && !on) {
		znMnPower(&z->cpu);
		zsg2Power(&z->voices);
		tms57002Power(&z->effects);
		z->base = now;
		z->soundAt = 0;
		z->place = z->pins = 0;
	}
	z->held = on;
}

struct ZnZoom* znzCreateFlash(int64_t now, const uint8_t* program, uint32_t programSize, const uint8_t* samples, uint32_t samplesSize) {
	struct ZnZoom* z = calloc(1, sizeof *z);
	if (!z) return NULL;
	z->rom = program, z->romSize = programSize;
	z->samples.data = samples, z->samples.size = samplesSize;
	z->flash = true;
	znzReset(z, now);
	return z;
}

struct ZnZoom* znzCreate(int64_t now) {
	const struct ArcMemory *program = arcMemory("taito_zoom:mn10200"), *voices = arcMemory("taito_zoom:zsg2");
	if (!program || !program->size || !voices) return NULL;
	struct ZnZoom* z = calloc(1, sizeof *z);
	if (!z) return NULL;
	z->rom = program->data, z->romSize = program->size;
	z->samples.data = voices->data, z->samples.size = voices->size;
	znzReset(z, now);
	return z;
}
void znzDestroy(struct ZnZoom* z) {
	free(z);
}

void znzState(struct ZnZoom* z, struct SaveState* s, int64_t now) {
	struct { int16_t samples[KEPT][2]; uint32_t count; } left;
	memset(&left, 0, sizeof left);
	left.count = z->made - z->taken < KEPT ? z->made - z->taken : KEPT;
	for (uint32_t i = 0; i < left.count; i++) memcpy(left.samples[i], z->ring[(z->made - left.count + i) & (RING - 1)], 4);
	STATE(s, z->cpu);
	STATE(s, z->voices);
	STATE(s, z->effects);
	STATE(s, z->ram);
	STATE(s, z->effectRam);
	STATE(s, z->shared);
	STATE(s, z->base);
	STATE(s, z->soundAt);
	STATE(s, z->part);
	STATE(s, z->place);
	STATE(s, z->level);
	STATE(s, z->pins);
	STATE(s, left);
	if (z->flash) STATE(s, z->held);
	if (!s->load || !s->data) return;
	STATE_BOOLS(&z->cpu.check, &z->held);
	z->base = stateClamp(z->base, 0, now);
	int64_t const at = (now - z->base) * CPU_UP / CPU_DOWN;
	z->cpu.clock = stateClamp(z->cpu.clock, at - 4000000, at + 100);
	z->soundAt = stateClamp(z->soundAt, z->cpu.clock - 4000000, z->cpu.clock);
	znMnLoaded(&z->cpu);
	zsg2Loaded(&z->voices);
	tms57002Loaded(&z->effects);
	z->part %= SPU_DOWN;
	z->level[0] &= 63, z->level[1] &= 63;
	z->taken = 0;
	z->made = left.count < KEPT ? left.count : KEPT;
	memcpy(z->ring, left.samples, sizeof left.samples);
}

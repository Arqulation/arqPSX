/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/gqsound.h"

#include "arcade/sets.h"
#include "k054539.h"
#include "m68k.h"
#include "psx.h"
#include "tms57002.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The memory map and the levels are as MAME's konami/konamigq.cpp notes them (BSD-3-Clause, see LICENSES/BSD-3-Clause-MAME.txt).
// It has the effects' sound go nowhere, but the program gives them 200 instructions and all of its sound; they're mixed in here as MAME has them on
// Konami's GX, whose sound board is all but the same.

enum {
	SECOND = 33868800, RING = 8192, KEPT = 512, BATCH = 16, ROM_SIZE = 0x80000, RAM_WORDS = 0x8000, EFFECT_RAM = 0x40000,
	// So many of the 68000's clocks are so many of the sound chips' and of the PlayStation CPU's cycles
	CLOCKS = 2500, CHIP = 5760, CYCLES = 10584,
	EFFECT_STEPS = 500,              // of the TMS57002's at 24 MHz, in a sample
	OUT_STEP = 160, OUT_PARTS = 147, // from 48,000 samples a second to the SPU's 44,100
	LATE = 1024,                     // cycles that a write to the samples may come early for the voices
};
enum { TIMER_ON = 1, PROGRAM_HIGH = 4, CONSTANTS_HIGH = 8, EFFECTS_RUN = 0x10, EFFECTS_CLOCK = 0x20 };  // the control register

struct GqSound {
	struct M68000 cpu;
	struct K054539 voices[2];
	struct Tms57002 effects;
	uint16_t ram[RAM_WORDS];
	uint8_t effectRam[EFFECT_RAM];
	int64_t base;                    // the CPU's cycle at the 68000's clock 0
	int64_t clock;                   // the 68000's
	uint8_t toSound[4], toHost[2];   // the 056800's
	bool asks, asksOn;               // its interrupt, and whether it may
	bool ticks;                      // the voices' timer has gone off
	bool held;                       // by the reset line
	uint8_t control;
	uint32_t part;                   // of the way between two samples, in 1/147
	// Not in the state as they are:
	int16_t ring[RING][2];
	uint32_t made, taken;
	const uint8_t* program;
	uint32_t programSize;
	uint8_t* samples;                // the ROM, then the RAM
	struct K054539Wiring wiring;
	bool log;
};

static struct GqSound* the;  // (the 68000's steps have no argument for whose they are)

// --- the chips

static int16_t clip(int32_t v) {
	return (int16_t) (v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

static void soundTo(struct GqSound* g) {
	int64_t const to = g->clock * CHIP / CLOCKS;
	struct Tms57002Memory const memory = { g->effectRam, EFFECT_RAM };
	int32_t out[2][BATCH][2];
	unsigned n;
	while ((n = k054539To(&g->voices[0], &g->wiring, to, out[0], BATCH))) {
		k054539To(&g->voices[1], &g->wiring, to, out[1], n);
		for (unsigned i = 0; i < n; i++, g->made++) {
			int32_t sum[2] = { out[0][i][0] + out[1][i][0], out[0][i][1] + out[1][i][1] };
			if (g->control & EFFECTS_CLOCK) {
				for (unsigned k = 0; k < 4; k++) tms57002In(&g->effects, k, clip(out[k >> 1][i][k & 1] / 2));
				if (g->control & EFFECTS_RUN) {
					tms57002Sample(&g->effects, &memory, EFFECT_STEPS);
					for (unsigned k = 0; k < 4; k++) sum[k & 1] += tms57002Out(&g->effects, k) * 3 / 10;
				}
			}
			for (int k = 0; k < 2; k++) g->ring[g->made & (RING - 1)][k] = clip(sum[k]);
		}
	}
	if (k054539Timer(&g->voices[0], to) && (g->control & TIMER_ON)) g->ticks = true;
	k054539Timer(&g->voices[1], to);  // (whose pin goes nowhere)
}

// --- the 68000

static uint8_t voicesRead(struct GqSound* g, int chip, uint32_t a) {
	return k054539Read(&g->voices[chip], &g->wiring, a >> 1 & 0x3FF);
}

static uint16_t otherRead(uint32_t a) {
	struct GqSound* g = the;
	if (a >= 0x200000 && a < 0x200500) {
		soundTo(g);
		// (its data register goes on with each read, and the 68000 reads both halves of a word)
		return (uint16_t) (voicesRead(g, 0, a) << 8 | voicesRead(g, 1, a));
	}
	if (a == 0x300000) {
		soundTo(g);
		return (uint16_t) (0xFF00 | tms57002Read(&g->effects));
	}
	if (a >= 0x400000 && a < 0x400020) {
		unsigned const reg = a >> 1 & 7;
		return (uint16_t) (0xFF00 | (reg < 4 ? g->toSound[reg] : 0));
	}
	if (a == 0x500000) {
		soundTo(g);
		return (uint16_t) (0xFFF8 | tms57002Ready(&g->effects) << 2 | tms57002Runs(&g->effects) << 1 | tms57002Empty(&g->effects));
	}
	if (g->log) fprintf(stderr, "gq sound: read %06x at %06x\n", a, g->cpu.r.pc);
	return 0xFFFF;
}

static inline uint16_t wordAt(uint32_t a) {
	struct GqSound* g = the;
	if (a < 0x80000) return a + 1 < g->programSize ? (uint16_t) (g->program[a] << 8 | g->program[a + 1]) : 0xFFFF;
	if (a >= 0x100000 && a < 0x110000) return g->ram[(a & 0xFFFF) >> 1];
	return otherRead(a);
}
static inline uint16_t busRead(bool upper, bool lower, uint32_t a) {
	if (a >= 0x200000 && a < 0x200500 && !(upper && lower)) {  // (one of the two chips alone)
		soundTo(the);
		uint8_t const v = voicesRead(the, lower, a);
		return (uint16_t) (v << 8 | v);
	}
	return wordAt(a);
}

static void controlWrite(struct GqSound* g, uint8_t v) {
	if (!(v & TIMER_ON)) g->ticks = false;
	tms57002LoadProgram(&g->effects, !(v & PROGRAM_HIGH));
	tms57002LoadC(&g->effects, !(v & CONSTANTS_HIGH));
	if (!(v & EFFECTS_RUN) && (g->control & EFFECTS_RUN)) tms57002Reset(&g->effects);
	g->control = v;
}

static void busWrite(bool upper, bool lower, uint32_t a, uint16_t v) {
	struct GqSound* g = the;
	if (a >= 0x100000 && a < 0x110000) {
		uint16_t const mask = (uint16_t) ((upper ? 0xFF00 : 0) | (lower ? 0x00FF : 0));
		uint16_t* const at = &g->ram[(a & 0xFFFF) >> 1];
		*at = (uint16_t) ((*at & ~mask) | (v & mask));
	} else if (a >= 0x200000 && a < 0x200500) {
		soundTo(g);
		int64_t const now = g->clock * CHIP / CLOCKS;
		if (upper) k054539Write(&g->voices[0], now, a >> 1 & 0x3FF, (uint8_t) (v >> 8));
		if (lower) k054539Write(&g->voices[1], now, a >> 1 & 0x3FF, (uint8_t) v);
	} else if (a == 0x580000) {  // (the DACs' reset)
	} else if (!lower) {
	} else if (a == 0x300000) {
		soundTo(g);
		tms57002Write(&g->effects, (uint8_t) v);
	} else if (a >= 0x400000 && a < 0x400020) {
		unsigned const reg = a >> 1 & 7;
		if (reg < 2) g->toHost[reg] = (uint8_t) v;
		if (reg == 4) {
			g->asksOn = v & 1;
			if (!g->asksOn) g->asks = false;
		}
	} else if (a == 0x500000) {
		soundTo(g);
		controlWrite(g, (uint8_t) v);
	} else if (g->log) {
		fprintf(stderr, "gq sound: write %06x = %04x at %06x\n", a, v, g->cpu.r.pc);
	}
}

#define m68k (the->cpu)
#define M68K_IDLE(clocks) ((void) (the->clock += (clocks)))
#define M68K_WAIT(clocks) ((void) (the->clock += (clocks)))
#define M68K_READ(upper, lower, address, data) busRead((upper), (lower), (address))
#define M68K_WRITE(upper, lower, address, data) busWrite((upper), (lower), (address), (data))
#define M68K_LOCKABLE true
#define M68K_SPLIT
#include "m68k.inc"

static int64_t clockAt(const struct GqSound* g, int64_t now) {
	return (now - g->base) * CLOCKS / CYCLES;
}

void gqsRun(struct GqSound* g, int64_t now) {
	the = g;
	int64_t const to = clockAt(g, now);
	while (g->clock < to) {
		int64_t until = to, next = k054539Next(&g->voices[0]);
		if (next != INT64_MAX) {
			next = (next * CLOCKS + CHIP - 1) / CHIP;
			if (next <= g->clock) {
				soundTo(g);
				next = g->clock + 1;
			}
			if (next < to) until = next;
		}
		int const level = g->ticks ? 2 : g->asks ? 1 : 0;
		if (g->held) g->clock = until;
		else if (level > g->cpu.r.i) m68kInterrupt((u32) (M68K_VECTOR_LEVEL1 + level - 1), (u32) level);
		else if (g->cpu.r.stop) g->clock = until;
		else m68kInstruction();
	}
	soundTo(g);
	int64_t const whole = to / CLOCKS;
	if (whole > 0) {
		g->base += whole * CYCLES;
		g->clock -= whole * CLOCKS;
		for (int i = 0; i < 2; i++) k054539Frame(&g->voices[i], whole * CHIP);
	}
}

// --- the PlayStation's side

uint8_t gqsRead(struct GqSound* g, int64_t now, unsigned reg) {
	gqsRun(g, now);
	return reg < 2 ? g->toHost[reg] : 0;
}
void gqsWrite(struct GqSound* g, int64_t now, unsigned reg, uint8_t v) {
	gqsRun(g, now);
	if (reg < 4) g->toSound[reg] = v;
	if (reg == 7 && g->asksOn) g->asks = true;
}

uint8_t gqsPcmRead(const struct GqSound* g, uint32_t at) {
	return at < GQS_PCM ? g->samples[ROM_SIZE + at] : 0xFF;
}
void gqsPcmWrite(struct GqSound* g, int64_t now, uint32_t at, uint8_t v) {
	if (at >= GQS_PCM) return;
	if (now - g->base > LATE + g->clock * CYCLES / CLOCKS) gqsRun(g, now);
	g->samples[ROM_SIZE + at] = v;
}

void gqsMix(struct GqSound* g, int64_t now, int16_t* samples, int n) {
	gqsRun(g, now);
	// (it keeps no more than a few samples behind the SPU's)
	uint32_t const most = (uint32_t) n * OUT_STEP / OUT_PARTS + 40;
	if (g->made - g->taken > most) g->taken = g->made - most + 32;
	for (int i = 0; i < n * 2 && g->made - g->taken >= 3; i += 2) {
		const int16_t* const a = g->ring[g->taken & (RING - 1)];
		const int16_t* const b = g->ring[(g->taken + 1) & (RING - 1)];
		for (int k = 0; k < 2; k++) samples[i + k] = clip(samples[i + k] + a[k] + (b[k] - a[k]) * (int32_t) g->part / OUT_PARTS);
		g->part += OUT_STEP;
		g->taken += g->part / OUT_PARTS;
		g->part %= OUT_PARTS;
	}
}

// --- starting it, and what's kept

static void cpuStart(struct GqSound* g) {
	int64_t const clock = g->clock;
	the = g;
	m68kPower();
	g->cpu.r.a[7] = (uint32_t) wordAt(0) << 16 | wordAt(2);
	g->cpu.r.pc = (uint32_t) wordAt(4) << 16 | wordAt(6);
	m_prefetch();
	m_prefetch();
	g->clock = clock;
}

void gqsHold(struct GqSound* g, int64_t now, bool on) {
	if (on == g->held) return;
	gqsRun(g, now);
	if (!on) cpuStart(g);
	g->held = on;
}

void gqsReset(struct GqSound* g, int64_t now) {
	g->base = now, g->clock = 0;
	for (int i = 0; i < 2; i++) k054539Power(&g->voices[i]);
	tms57002Power(&g->effects);
	memset(g->ram, 0, sizeof g->ram);
	memset(g->effectRam, 0, sizeof g->effectRam);
	memset(g->samples + ROM_SIZE, 0, GQS_PCM);
	memset(g->toSound, 0, sizeof g->toSound);
	memset(g->toHost, 0, sizeof g->toHost);
	g->asks = g->asksOn = g->ticks = false;
	g->control = 0;
	g->part = g->made = g->taken = 0;
	cpuStart(g);
	g->held = true;  // (until the PlayStation's CPU lets it go)
}

struct GqSound* gqsCreate(int64_t now) {
	const struct ArcMemory *program = arcMemory("soundcpu"), *voices = arcMemory("k054539");
	if (!program || !voices || voices->size > ROM_SIZE) return NULL;
	struct GqSound* g = calloc(1, sizeof *g);
	if (!g) return NULL;
	g->samples = calloc(1, ROM_SIZE + GQS_PCM);
	if (!g->samples) {
		free(g);
		return NULL;
	}
	memcpy(g->samples, voices->data, voices->size);
	g->program = program->data, g->programSize = program->size;
	k054539Rom(&g->wiring, g->samples, ROM_SIZE + GQS_PCM);
	g->log = getenv("PSX_ARCLOG") != NULL;
	gqsReset(g, now);
	return g;
}
void gqsDestroy(struct GqSound* g) {
	if (!g) return;
	free(g->samples);
	free(g);
}

void gqsState(struct GqSound* g, struct SaveState* s, int64_t now) {
	struct { int16_t samples[KEPT][2]; uint32_t count; } left;
	memset(&left, 0, sizeof left);
	left.count = g->made - g->taken < KEPT ? g->made - g->taken : KEPT;
	for (uint32_t i = 0; i < left.count; i++) memcpy(left.samples[i], g->ring[(g->made - left.count + i) & (RING - 1)], 4);
	STATE(s, g->cpu);
	STATE(s, g->voices);
	STATE(s, g->effects);
	STATE(s, g->ram);
	STATE(s, g->effectRam);
	stateBytes(s, g->samples + ROM_SIZE, GQS_PCM);
	STATE(s, g->base);
	STATE(s, g->clock);
	STATE(s, g->toSound);
	STATE(s, g->toHost);
	STATE(s, g->asks);
	STATE(s, g->asksOn);
	STATE(s, g->ticks);
	STATE(s, g->held);
	STATE(s, g->control);
	STATE(s, g->part);
	STATE(s, left);
	if (!s->load || !s->data) return;
	STATE_BOOLS(&g->asks, &g->asksOn, &g->ticks, &g->held);
	the = g;
	m68kLoaded();
	for (int i = 0; i < 2; i++) k054539Loaded(&g->voices[i]);
	tms57002Loaded(&g->effects);
	g->base = stateClamp(g->base, now - SECOND, now);
	g->clock = stateClamp(g->clock, 0, clockAt(g, now) + 1000);
	g->part %= OUT_PARTS;
	g->taken = 0;
	g->made = left.count < KEPT ? left.count : KEPT;
	memcpy(g->ring, left.samples, sizeof left.samples);
}

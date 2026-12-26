/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/zn68k.h"

#include "arcade/sets.h"
#include "m68k.h"
#include "psx.h"
#include "ymf271.h"
#include "ymz280b.h"

#include <stdlib.h>
#include <string.h>

// The memory maps and the levels are as MAME's sony/zn.cpp notes them (BSD-3-Clause, see LICENSES/BSD-3-Clause-MAME.txt).

enum { RING = 8192, KEPT = 512, BATCH = 64, SECOND = 33868800 };
// Both boards' chips have half of the PlayStation CPU's clock, so that so many of the 68000's clocks are a whole number of theirs and of its cycles
struct Rate {
	int clocks, chip, cycles;
};
static const struct Rate raizing = { 625, 882, 1764 }, atlusRate = { 3125, 5292, 10584 };

struct Zn68k {
	struct M68000 cpu;
	union {
		struct Ymf271 fm;    // Raizing's
		struct Ymz280b pcm;  // Atlus's
	} chip;
	uint16_t ram[0x40000];
	int64_t base;            // the CPU's cycle at the 68000's clock 0
	int64_t clock;           // the 68000's
	uint16_t latch;
	bool asks;               // for the 68000's interrupt
	// Not in the state as they are:
	int16_t ring[RING][2];
	uint32_t made, taken;
	bool atlus;
	struct Rate rate;
	const uint8_t* rom;
	uint32_t romSize, ramWords;
	struct Ymf271Bus fmRom;
	struct Ymz280bRom pcmRom;
};

static struct Zn68k* the;  // (the 68000's steps have no argument for whose they are)

// --- the chips

static int16_t clip(int32_t v) {
	return (int16_t) (v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

static void chipTo(struct Zn68k* f) {
	int64_t const to = f->clock * f->rate.chip / f->rate.clocks;
	unsigned n;
	if (f->atlus) {
		int32_t out[BATCH][2];
		while ((n = ymz280bTo(&f->chip.pcm, &f->pcmRom, to, out, BATCH))) {
			for (unsigned i = 0; i < n; i++, f->made++) {
				// (0.7 of what it is alone: twice the SPU's level, as in MAME)
				for (int k = 0; k < 2; k++) f->ring[f->made & (RING - 1)][k] = clip(out[i][k] / 256 * 179 / 256);
			}
		}
	} else {
		int32_t out[BATCH][4];
		while ((n = ymf271To(&f->chip.fm, &f->fmRom, to, out, BATCH))) {
			for (unsigned i = 0; i < n; i++, f->made++) {
				for (int k = 0; k < 2; k++) f->ring[f->made & (RING - 1)][k] = clip(out[i][k] / 4);
			}
		}
	}
}

// --- the 68000

static uint16_t otherRead(uint32_t a) {
	struct Zn68k* f = the;
	if (f->atlus) {
		if (a == 0x100000) {
			f->asks = false;
			return f->latch;
		}
		if (a == 0x200000 || a == 0x200002) {
			chipTo(f);
			return (uint16_t) (0xFF00 | ymz280bRead(&f->chip.pcm, &f->pcmRom, a >> 1 & 1));
		}
	} else {
		if (a >= 0x100000 && a < 0x100020) {
			chipTo(f);
			return (uint16_t) (0xFF00 | ymf271Read(&f->chip.fm, &f->fmRom, a >> 1 & 15));
		}
		if (a == 0x180008) return (uint16_t) (0xFF00 | (f->latch & 0xFF));
	}
	return 0xFFFF;
}

static inline uint16_t busRead(uint32_t a) {
	struct Zn68k* f = the;
	if (a < 0x80000) return a + 1 < f->romSize ? (uint16_t) (f->rom[a] << 8 | f->rom[a + 1]) : 0xFFFF;
	uint32_t const at = (a - (f->atlus ? 0x700000 : 0x80000)) >> 1;
	return at < f->ramWords && at < sizeof f->ram / 2 ? f->ram[at] : otherRead(a);
}

static void busWrite(bool upper, bool lower, uint32_t a, uint16_t v) {
	struct Zn68k* f = the;
	uint32_t const at = (a - (f->atlus ? 0x700000 : 0x80000)) >> 1;
	if (at < f->ramWords && at < sizeof f->ram / 2) {
		uint16_t const mask = (uint16_t) ((upper ? 0xFF00 : 0) | (lower ? 0x00FF : 0));
		f->ram[at] = (uint16_t) ((f->ram[at] & ~mask) | (v & mask));
	} else if (!lower) {
	} else if (f->atlus && (a == 0x200000 || a == 0x200002)) {
		chipTo(f);
		ymz280bWrite(&f->chip.pcm, &f->pcmRom, a >> 1 & 1, (uint8_t) v);
	} else if (!f->atlus && a >= 0x100000 && a < 0x100020) {
		chipTo(f);
		ymf271Write(&f->chip.fm, &f->fmRom, a >> 1 & 15, (uint8_t) v);
	}
}

#define m68k (the->cpu)
#define M68K_IDLE(clocks) ((void) (the->clock += (clocks)))
#define M68K_WAIT(clocks) ((void) (the->clock += (clocks)))
#define M68K_READ(upper, lower, address, data) busRead(address)
#define M68K_WRITE(upper, lower, address, data) busWrite((upper), (lower), (address), (data))
#define M68K_LOCKABLE true
#define M68K_SPLIT
#include "m68k.inc"

static int64_t clockAt(const struct Zn68k* f, int64_t now) {
	return (now - f->base) * f->rate.clocks / f->rate.cycles;
}

void zn6Run(struct Zn68k* f, int64_t now) {
	the = f;
	int64_t const to = clockAt(f, now);
	while (f->clock < to) {
		int64_t until = to;
		int level = 0;
		if (f->atlus) {
			int64_t next = ymz280bNext(&f->chip.pcm);
			if (next != INT64_MAX) {
				next = (next * f->rate.clocks + f->rate.chip - 1) / f->rate.chip;
				if (next <= f->clock) {
					chipTo(f);
					next = f->clock + 1;
				}
				until = next < to ? next : to;
			}
			level = f->asks ? 3 : ymz280bIrq(&f->chip.pcm) ? 2 : 0;
		} else if (f->asks) {
			level = 2;
		}
		if (level > f->cpu.r.i) {
			if (!f->atlus) f->asks = false;
			m68kInterrupt((u32) (M68K_VECTOR_LEVEL1 + level - 1), (u32) level);
		} else if (f->cpu.r.stop) {
			f->clock = until;
		} else {
			m68kInstruction();
		}
	}
	chipTo(f);
	int64_t const whole = to / f->rate.clocks;
	if (whole > 0) {
		f->base += whole * f->rate.cycles;
		f->clock -= whole * f->rate.clocks;
		if (f->atlus) ymz280bFrame(&f->chip.pcm, whole * f->rate.chip); else ymf271Frame(&f->chip.fm, whole * f->rate.chip);
	}
}

void zn6Send(struct Zn68k* f, int64_t now, uint16_t v) {
	zn6Run(f, now);
	f->latch = v;
	if (f->atlus) f->asks = true;
}
void zn6Ask(struct Zn68k* f, int64_t now) {
	zn6Run(f, now);
	f->asks = true;
}

void zn6Mix(struct Zn68k* f, int64_t now, int16_t* samples, int n) {
	zn6Run(f, now);
	uint32_t const each = f->atlus ? 2 : 1;  // of its samples to one of the SPU's
	// (it keeps no more than a few samples behind the SPU's)
	uint32_t const most = (uint32_t) n * each + 40;
	if (f->made - f->taken > most) f->taken = f->made - most + 32;
	for (int i = 0; i < n * 2 && f->made - f->taken >= each; i += 2, f->taken += each) {
		for (int k = 0; k < 2; k++) {
			int32_t sum = f->ring[f->taken & (RING - 1)][k];
			if (each == 2) sum = (sum + f->ring[(f->taken + 1) & (RING - 1)][k]) / 2;
			samples[i + k] = clip(samples[i + k] + sum);
		}
	}
}

// --- starting it, and what's kept

void zn6Reset(struct Zn68k* f, int64_t now) {
	the = f;
	memset(&f->chip, 0, sizeof f->chip);
	if (f->atlus) ymz280bPower(&f->chip.pcm); else ymf271Power(&f->chip.fm);
	memset(f->ram, 0, sizeof f->ram);
	f->base = now;
	f->latch = 0, f->asks = false;
	f->made = f->taken = 0;
	m68kPower();
	f->cpu.r.a[7] = (uint32_t) busRead(0) << 16 | busRead(2);
	f->cpu.r.pc = (uint32_t) busRead(4) << 16 | busRead(6);
	m_prefetch();
	m_prefetch();
	f->clock = 0;
}

struct Zn68k* zn6Create(int64_t now, bool atlus) {
	const struct ArcMemory *program = arcMemory("audiocpu"), *voices = arcMemory(atlus ? "ymz280b" : "ymf");
	if (!program || program->size < 0x20000 || !voices) return NULL;
	struct Zn68k* f = calloc(1, sizeof *f);
	if (!f) return NULL;
	f->atlus = atlus;
	f->rate = atlus ? atlusRate : raizing;
	f->rom = program->data, f->romSize = program->size;
	f->ramWords = atlus ? 0x8000 : 0x40000;
	f->fmRom.data = f->pcmRom.data = voices->data, f->fmRom.size = f->pcmRom.size = voices->size;
	zn6Reset(f, now);
	return f;
}
void zn6Destroy(struct Zn68k* f) {
	free(f);
}

void zn6State(struct Zn68k* f, struct SaveState* s, int64_t now) {
	struct { int16_t samples[KEPT][2]; uint32_t count; } left;
	memset(&left, 0, sizeof left);
	left.count = f->made - f->taken < KEPT ? f->made - f->taken : KEPT;
	for (uint32_t i = 0; i < left.count; i++) memcpy(left.samples[i], f->ring[(f->made - left.count + i) & (RING - 1)], 4);
	STATE(s, f->cpu);
	STATE(s, f->chip);
	STATE(s, f->ram);
	STATE(s, f->base);
	STATE(s, f->clock);
	STATE(s, f->latch);
	STATE(s, f->asks);
	STATE(s, left);
	if (!s->load || !s->data) return;
	STATE_BOOLS(&f->asks);
	the = f;
	m68kLoaded();
	if (f->atlus) ymz280bLoaded(&f->chip.pcm); else ymf271Loaded(&f->chip.fm);
	f->base = stateClamp(f->base, now - SECOND, now);
	f->clock = stateClamp(f->clock, 0, clockAt(f, now) + 1000);
	f->taken = 0;
	f->made = left.count < KEPT ? left.count : KEPT;
	memcpy(f->ring, left.samples, sizeof left.samples);
}

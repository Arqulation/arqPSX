/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/twsound.h"

#include "arcade/rf5c400.h"
#include "arcade/sets.h"
#include "ata.h"
#include "m68k.h"
#include "psx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The memory map and the levels are as MAME's konami/twinkle.cpp notes them (BSD-3-Clause, see LICENSES/BSD-3-Clause-MAME.txt).

enum { RING = 8192, KEPT = 512, SECOND = 33868800, HERTZ = 16000000, CLOCKS = 625, CYCLES = 1323, SAMPLE = 768 };
enum { SHARED = 0x400, TO_SOUND = 0x3FE };  // (a byte left there by the main board calls the 68000)
enum { TICK = HERTZ / 60 };
enum { ON_TICK = 0x80, ON_DMA = 0x100, ON_CALL = 0x200, ON_DISK = 0x400 };  // its control register: 0 takes the interrupt back

enum { BLOCK = ATA_SECTOR / 2, BLOCKS = RF5C400_WORDS / BLOCK, OWN = 256 };
static const uint32_t COUNTS = 0x80000000;

struct TwSound {
	struct M68000 cpu;
	struct Rf5c400 chip;
	struct Ata ata;
	struct AtaKept kept;
	uint16_t ram[0x20000];
	uint8_t shared[SHARED];
	int64_t base;            // the CPU's cycle at the 68000's clock 0
	int64_t clock, tick;     // the 68000's; when it's called next
	int64_t sampleAt;        // the CPU's cycle that the chip's next sample is due
	uint32_t rises, dmaAt;
	uint16_t control, bank;
	uint8_t calls;           // interrupts asked for, a bit for each level
	// Not in the state as they are:
	uint16_t* wave;          // (32 MB, of which the board has 24; a state has it by its blocks)
	int16_t ring[RING][2];
	uint32_t made, taken;
	uint32_t* source;        // for each BLOCK of wave: 0 for all zeros, 1 for its own, COUNTS and a word that the others count up from, or the disk's sector that's in it, +2
	uint32_t coming;         // the sector that's being put there, +2
	bool log;
	struct AtaDisk* disk;
	const uint8_t* rom;
	uint32_t romSize;
};

static struct TwSound* the;  // (the 68000's steps have no argument for whose they are)

static int16_t clip(int32_t v) {
	return (int16_t) (v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

static int64_t cycleOf(const struct TwSound* f) {
	return f->base + f->clock * CYCLES / CLOCKS;
}

static void chipTo(struct TwSound* f) {
	for (int64_t const to = cycleOf(f); f->sampleAt <= to; f->sampleAt += SAMPLE, f->made++) {
		int32_t out[2];
		rf5c400Sample(&f->chip, f->wave, out);
		for (int k = 0; k < 2; k++) f->ring[f->made & (RING - 1)][k] = clip(out[k]);
	}
}

// --- the disk

static void diskMoved(struct TwSound* f) {
	if (ataDmaAsks(&f->ata)) {
		chipTo(f);
		while (ataDmaAsks(&f->ata)) {
			uint32_t const at = (f->bank * 0x400000u + f->dmaAt++) & (RF5C400_WORDS - 1);
			if (!(at % BLOCK)) f->coming = f->ata.at || f->kept.count || ataPlace(&f->ata) + 2 >= COUNTS ? 0 : ataPlace(&f->ata) + 2;
			f->wave[at] = ataRead(f->disk, &f->ata, &f->kept, ATA_DATA, f->clock);
			f->source[at / BLOCK] = at % BLOCK == BLOCK - 1 && f->coming ? f->coming : 1;
		}
	}
	if (f->ata.rises != f->rises && f->control & ON_DISK) f->calls |= 1 << 6;
	f->rises = f->ata.rises;
}

// --- the 68000

static uint16_t otherRead(uint32_t a) {
	struct TwSound* f = the;
	if (a >= 0x280000 && a < 0x280800) {
		unsigned const at = a >> 1 & (SHARED - 1);
		if (at == TO_SOUND) f->calls &= (uint8_t) ~(1 << 4);
		return (uint16_t) (0xFF00 | f->shared[at]);
	}
	if (a >= 0x300000 && a < 0x300010) {
		uint16_t const v = ataRead(f->disk, &f->ata, &f->kept, a >> 1 & 7, f->clock);
		diskMoved(f);
		return v;
	}
	if (a >= 0x400000 && a < 0x401000) {
		chipTo(f);
		return rf5c400Read(&f->chip, f->wave, a >> 1 & 0x7FF);
	}
	return a == 0x200000 ? 0xFFFF : 0;
}

static inline uint16_t busRead(uint32_t a) {
	struct TwSound* f = the;
	a &= 0xFFFFFE;
	if (a < 0x80000) return a + 1 < f->romSize ? (uint16_t) (f->rom[a] << 8 | f->rom[a + 1]) : 0xFFFF;
	if (a >= 0x100000 && a < 0x140000) return f->ram[(a - 0x100000) >> 1];
	if (a >= 0x800000) return f->wave[(f->bank * 0x400000u + ((a - 0x800000) >> 1)) & (RF5C400_WORDS - 1)];
	return otherRead(a);
}

static void put(uint16_t* to, uint16_t v, uint16_t mask) {
	*to = (uint16_t) ((*to & ~mask) | (v & mask));
}

static void busWrite(bool upper, bool lower, uint32_t a, uint16_t v) {
	struct TwSound* f = the;
	uint16_t const mask = (uint16_t) ((upper ? 0xFF00 : 0) | (lower ? 0x00FF : 0));
	a &= 0xFFFFFE;
	if (a >= 0x100000 && a < 0x140000) {
		put(&f->ram[(a - 0x100000) >> 1], v, mask);
	} else if (a >= 0x800000) {
		chipTo(f);
		uint32_t const at = (f->bank * 0x400000u + ((a - 0x800000) >> 1)) & (RF5C400_WORDS - 1);
		uint16_t const was = f->wave[at];
		put(&f->wave[at], v, mask);
		if (f->wave[at] != was) f->source[at / BLOCK] = 1;
	} else if (a >= 0x400000 && a < 0x401000) {
		chipTo(f);
		rf5c400Write(&f->chip, f->wave, a >> 1 & 0x7FF, v);
	} else if (a >= 0x300000 && a < 0x300010) {
		if (f->log && (a >> 1 & 7) == 7) {
			fprintf(stderr, "twinkle disk command %02x: sector %02x%02x%02x%02x, count %u, to %x:%06x\n", v & 0xFF, f->ata.head, f->ata.high, f->ata.low, f->ata.number, f->ata.count, f->bank, f->dmaAt);
		}
		bool const clean = !f->kept.count;
		ataWrite(f->disk, &f->ata, &f->kept, a >> 1 & 7, a & 0xE ? v & 0xFF : v, f->clock);
		if (clean && f->kept.count) for (uint32_t b = 0; b < BLOCKS; b++) f->source[b] = f->source[b] != 0;
		diskMoved(f);
	} else if (a >= 0x280000 && a < 0x280800) {
		if (lower) f->shared[a >> 1 & (SHARED - 1)] = (uint8_t) v;
	} else switch (a) {
	case 0x230000: {
		uint16_t was = f->control;
		put(&f->control, v, mask);
		was &= (uint16_t) ~f->control;
		if (was & ON_TICK) f->calls &= (uint8_t) ~(1 << 1);
		if (was & ON_DMA) f->calls &= (uint8_t) ~(1 << 2);
		if (was & ON_CALL) f->calls &= (uint8_t) ~(1 << 4);
		if (was & ON_DISK) f->calls &= (uint8_t) ~(1 << 6);
		break;
	}
	case 0x240000: f->dmaAt = (f->dmaAt & 0xFFFF0000) | v; break;
	case 0x250000: f->dmaAt = (f->dmaAt & 0xFFFF) | (uint32_t) v << 16; break;
	case 0x260000: f->bank = v & 3; break;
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

void twsRun(struct TwSound* f, int64_t now) {
	the = f;
	int64_t const to = (now - f->base) * CLOCKS / CYCLES;
	while (f->clock < to) {
		if (f->clock >= f->tick) {
			f->tick += TICK;
			if (f->control & ON_TICK) f->calls |= 1 << 1;
		}
		if (f->clock >= f->ata.due) {
			ataHappen(f->disk, &f->ata, &f->kept, f->clock);
			diskMoved(f);
		}
		int level = 0;
		for (int i = 6; i > 0 && !level; i--) if (f->calls >> i & 1) level = i;
		if (level > f->cpu.r.i) {
			m68kInterrupt((u32) (M68K_VECTOR_LEVEL1 + level - 1), (u32) level);
		} else if (f->cpu.r.stop) {
			int64_t until = f->tick < to ? f->tick : to;
			if (f->ata.due < until) until = f->ata.due;
			f->clock = until > f->clock ? until : f->clock + 1;
		} else {
			m68kInstruction();
		}
	}
	chipTo(f);
	int64_t const whole = to / CLOCKS;
	if (whole > 0) {
		f->base += whole * CYCLES;
		f->clock -= whole * CLOCKS;
		f->tick -= whole * CLOCKS;
		ataFrame(&f->ata, whole * CLOCKS);
	}
}

uint8_t twsRead(struct TwSound* f, int64_t now, unsigned at) {
	twsRun(f, now);
	return f->shared[at & (SHARED - 1)];
}
void twsWrite(struct TwSound* f, int64_t now, unsigned at, uint8_t v) {
	twsRun(f, now);
	f->shared[at & (SHARED - 1)] = v;
	if ((at & (SHARED - 1)) == TO_SOUND) f->calls |= 1 << 4;
}

void twsMix(struct TwSound* f, int64_t now, int16_t* samples, int n) {
	twsRun(f, now);
	// (it keeps no more than a few samples behind the SPU's)
	uint32_t const most = (uint32_t) n + 40;
	if (f->made - f->taken > most) f->taken = f->made - most + 32;
	for (int i = 0; i < n * 2 && f->made != f->taken; i += 2, f->taken++) {
		for (int k = 0; k < 2; k++) samples[i + k] = clip(samples[i + k] + f->ring[f->taken & (RING - 1)][k]);
	}
}

// --- starting it, and what's kept

void twsReset(struct TwSound* f, int64_t now) {
	the = f;
	rf5c400Power(&f->chip);
	memset(f->ram, 0, sizeof f->ram);
	memset(f->shared, 0, sizeof f->shared);
	f->base = f->sampleAt = now;
	f->tick = TICK;
	f->control = f->bank = 0, f->calls = 0, f->dmaAt = 0;
	f->made = f->taken = 0;
	f->clock = 0;
	ataPower(f->disk, &f->ata);
	f->rises = f->ata.rises;
	m68kPower();
	f->cpu.r.a[7] = (uint32_t) busRead(0) << 16 | busRead(2);
	f->cpu.r.pc = (uint32_t) busRead(4) << 16 | busRead(6);
	m_prefetch();
	m_prefetch();
	f->clock = 0;
}

struct TwSound* twsCreate(int64_t now, const char* disk, char* problem, size_t size) {
	const struct ArcMemory* program = arcMemory("audiocpu");
	if (!program || program->size < 0x20000) {
		snprintf(problem, size, "its sound program isn't there");
		return NULL;
	}
	struct TwSound* f = calloc(1, sizeof *f);
	if (f) f->wave = calloc(RF5C400_WORDS, 2), f->source = calloc(RF5C400_WORDS / BLOCK, 4);
	if (!f || !f->wave || !f->source) snprintf(problem, size, "not enough memory");
	if (!f || !f->wave || !f->source || !(f->disk = ataOpen(disk, HERTZ, problem, size))) {
		twsDestroy(f);
		return NULL;
	}
	f->rom = program->data, f->romSize = program->size;
	f->log = getenv("PSX_ARCLOG") != NULL;
	twsReset(f, now);
	return f;
}
void twsDestroy(struct TwSound* f) {
	if (!f) return;
	if (f->disk) ataClose(f->disk);
	free(f->wave);
	free(f->source);
	free(f);
}

// The memory is full of sectors, so a state has which ones they are, and the few other blocks that hold something else.
struct Own {
	uint32_t count, at[OWN];
	uint16_t words[OWN][BLOCK];
};
static void waveState(struct TwSound* f, struct SaveState* s) {
	static uint32_t was[BLOCKS];
	static struct Own own;
	bool const loads = s->load && s->data;
	memset(&own, 0, sizeof own);
	if (loads) memcpy(was, f->source, sizeof was);
	else if (s->data) for (uint32_t b = 0; b < BLOCKS; b++) if (f->source[b] == 1) {
		// (the board's test of its memory leaves it full of numbers that count up)
		const uint16_t* const words = &f->wave[b * BLOCK];
		unsigned n = 1;
		while (n < BLOCK && words[n] == (uint16_t) (words[0] + n)) n++;
		if (n == BLOCK) f->source[b] = COUNTS | words[0];
		if (n == BLOCK || own.count == OWN) continue;
		own.at[own.count] = b;
		memcpy(own.words[own.count++], words, ATA_SECTOR);
	}
	stateBytes(s, f->source, sizeof was);
	STATE(s, own);
	if (!loads) return;
	for (uint32_t b = 0; b < BLOCKS; b++) {
		uint8_t bytes[ATA_SECTOR];
		uint16_t* const to = &f->wave[b * BLOCK];
		if (f->source[b] == was[b] && was[b] != 1) continue;
		if (f->source[b] & COUNTS) {
			f->source[b] &= COUNTS | 0xFFFF;
			for (int i = 0; i < BLOCK; i++) to[i] = (uint16_t) (f->source[b] + (unsigned) i);
		} else if (f->source[b] > 1 && ataSector(f->disk, &f->kept, f->source[b] - 2, bytes)) {
			for (int i = 0; i < BLOCK; i++) to[i] = (uint16_t) (bytes[i * 2] | bytes[i * 2 + 1] << 8);
		} else {
			f->source[b] = f->source[b] == 1;
			memset(to, 0, ATA_SECTOR);
		}
	}
	for (uint32_t i = 0; i < own.count && i < OWN; i++) {
		if (own.at[i] < BLOCKS && f->source[own.at[i]] == 1) memcpy(&f->wave[own.at[i] * BLOCK], own.words[i], ATA_SECTOR);
	}
}

void twsState(struct TwSound* f, struct SaveState* s, int64_t now) {
	struct { int16_t samples[KEPT][2]; uint32_t count; } left;
	memset(&left, 0, sizeof left);
	left.count = f->made - f->taken < KEPT ? f->made - f->taken : KEPT;
	for (uint32_t i = 0; i < left.count; i++) memcpy(left.samples[i], f->ring[(f->made - left.count + i) & (RING - 1)], 4);
	STATE(s, f->cpu);
	STATE(s, f->chip);
	STATE(s, f->ata);
	STATE(s, f->kept);
	STATE(s, f->ram);
	STATE(s, f->shared);
	STATE(s, f->base);
	STATE(s, f->clock);
	STATE(s, f->tick);
	STATE(s, f->sampleAt);
	STATE(s, f->rises);
	STATE(s, f->dmaAt);
	STATE(s, f->control);
	STATE(s, f->bank);
	STATE(s, f->calls);
	STATE(s, f->coming);
	STATE(s, left);
	if (s->load && s->data) ataKeptLoaded(&f->kept);
	waveState(f, s);
	if (!s->load || !s->data) return;
	the = f;
	m68kLoaded();
	rf5c400Loaded(&f->chip);
	ataLoaded(f->disk, &f->ata);
	f->base = stateClamp(f->base, now - SECOND, now);
	f->clock = stateClamp(f->clock, 0, (now - f->base) * CLOCKS / CYCLES + 1000);
	f->tick = stateClamp(f->tick, f->clock - TICK, f->clock + TICK);
	f->sampleAt = stateClamp(f->sampleAt, now - SECOND, now + SAMPLE * 2);
	if (f->ata.due != INT64_MAX) f->ata.due = stateClamp(f->ata.due, f->clock - HERTZ, f->clock + 60 * (int64_t) HERTZ);
	f->bank &= 3;
	f->taken = 0;
	f->made = left.count < KEPT ? left.count : KEPT;
	memcpy(f->ring, left.samples, sizeof left.samples);
}

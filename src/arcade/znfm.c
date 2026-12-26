/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/znfm.h"

#include "arcade/sets.h"
#include "ay8910.h"
#include "opnb.h"
#include "psx.h"
#include "z80.h"

#include <stdlib.h>
#include <string.h>

// The memory map, the levels and what Taito's TC0140SYT does are as MAME's sony/zn.cpp and shared/taitosnd.cpp note them
// (BSD-3-Clause, see LICENSES/BSD-3-Clause-MAME.txt).

#define AY8910_NAME(x) znAy##x
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "ay8910.inc"
#pragma GCC diagnostic pop

enum {
	Z80_UP = 625, Z80_DOWN = 5292,          // its clocks in the CPU's cycles: 4 MHz to 33.8688
	SAMPLE_CLOCKS = OPNB_CLOCKS / 2,        // the chip's samples in them: it has 8 MHz
	BUSY_CLOCKS = OPNB_BUSY / 2,
	SPU_UP = 5000, SPU_DOWN = 3969,         // and as many of them to one of the SPU's: 55555.56 Hz to 44100
	PSG_STEP = 32,                          // of the chip's clocks
	RING = 4096, KEPT = 256,
};
enum { FROM_MAIN_LOW = 1, FROM_MAIN_HIGH = 2, TO_MAIN_LOW = 4, TO_MAIN_HIGH = 8 };  // which pairs of nibbles wait to be read

struct ZnFm {
	struct Z80 cpu;
	struct Opnb chip;
	struct Ay8910 psg;
	uint8_t ram[0x2000];
	int64_t base;     // the CPU's cycle at the Z80's clock 0
	int64_t clock;    // the Z80's
	int64_t chipAt;   // the chip's next sample
	int64_t busy;     // until when it says it is
	int32_t rest;     // the level that the capacitor after the PSG is at
	uint32_t part;    // how much of the ring's first sample the SPU's have had, in SPU_DOWNths
	uint8_t psgLeft;  // the chip's clocks left of the PSG's last step
	uint8_t psgLevel[3];
	uint8_t bank;
	uint8_t toSub[4], toMain[4], mainAt, subAt, waits;
	bool asks, held, nmi, nmiLine;
	// Not in the state as they are:
	int16_t ring[RING][2];
	uint32_t made, taken;
	const uint8_t* rom;
	uint32_t romSize;
	struct OpnbRom samples;
};

static struct ZnFm* the;  // (the Z80's steps have no argument for whose they are)

// --- the chip

static int32_t psgSound(struct ZnFm* f) {
	enum { ENVELOPE = 16, DC = 14 };
	// 1.5 dB a step: a channel's own 16 levels are the first and the odd ones, the envelope's are all of them.
	static const int32_t levels[32] = {
		0, 91, 108, 128, 152, 181, 215, 256, 304, 362, 431, 512, 609, 724, 861, 1024,
		1218, 1448, 1722, 2048, 2435, 2896, 3444, 4096, 4871, 5793, 6889, 8192, 9742, 11585, 13777, 16384,
	};
	struct Ay8910* a = &f->psg;
	int32_t sum = 0;
	for (int left = OPNB_CLOCKS; left;) {
		if (!f->psgLeft) znAyStep(a, f->psgLevel), f->psgLeft = PSG_STEP;
		int const n = left < f->psgLeft ? left : f->psgLeft;
		for (int c = 0; c < 3; c++) {
			uint8_t const v = f->psgLevel[c] & 15;
			bool const upper = v && (!(a->regs[8 + c] & ENVELOPE) || a->envelopeHolding || a->envelopeHalf == (a->envelopeAttack != 0));
			sum += levels[v * 2 + upper] * n;
		}
		f->psgLeft = (uint8_t) (f->psgLeft - n), left -= n;
	}
	int32_t const sound = sum / OPNB_CLOCKS - f->rest / (1 << DC);
	f->rest += sound;
	return sound / 2;  // (three quarters of what it is beside the FM, whose unit has the three channels at two thirds)
}

static void chipTo(struct ZnFm* f) {
	for (; f->chipAt + SAMPLE_CLOCKS <= f->clock; f->chipAt += SAMPLE_CLOCKS) {
		int32_t out[2];
		opnbClock(&f->chip, &f->samples, out);
		int32_t const psg = psgSound(f);
		for (int k = 0; k < 2; k++) {
			int32_t const v = out[k] + psg;
			f->ring[f->made & (RING - 1)][k] = (int16_t) (v > 32767 ? 32767 : v < -32768 ? -32768 : v);
		}
		f->made++;
	}
}

// --- Taito's chip

static void restart(struct ZnFm* f);
static void nmiLine(struct ZnFm* f) {
	bool const line = f->asks && (f->waits & (FROM_MAIN_LOW | FROM_MAIN_HIGH));
	if (line && !f->nmiLine) f->nmi = true;
	f->nmiLine = line;
}

void znfPlace(struct ZnFm* f, int64_t now, uint8_t v) {
	znfRun(f, now);
	f->mainAt = v & 15;
}
void znfWrite(struct ZnFm* f, int64_t now, uint8_t v) {
	znfRun(f, now);
	v &= 15;
	if (f->mainAt < 4) {
		f->toSub[f->mainAt] = v;
		if (f->mainAt & 1) f->waits |= f->mainAt == 1 ? FROM_MAIN_LOW : FROM_MAIN_HIGH;
		f->mainAt++;
		nmiLine(f);
	} else if (f->mainAt == 4) {
		if (f->held && !v) {
			restart(f);
		}
		f->held = v;
	}
}
uint8_t znfRead(struct ZnFm* f, int64_t now) {
	znfRun(f, now);
	if (f->mainAt == 4) return f->waits;
	if (f->mainAt > 4) return 0;
	if (f->mainAt & 1) f->waits &= (uint8_t) ~(f->mainAt == 1 ? TO_MAIN_LOW : TO_MAIN_HIGH);
	return f->toMain[f->mainAt++];
}

static void subWrite(struct ZnFm* f, uint8_t v) {
	if (f->subAt < 4) {
		f->toMain[f->subAt] = v & 15;
		if (f->subAt & 1) f->waits |= f->subAt == 1 ? TO_MAIN_LOW : TO_MAIN_HIGH;
		f->subAt++;
	} else if (f->subAt == 5 || f->subAt == 6) {
		f->asks = f->subAt == 6;
		nmiLine(f);
	}
}
static uint8_t subRead(struct ZnFm* f) {
	if (f->subAt == 4) return f->waits;
	if (f->subAt > 4) return 0;
	uint8_t const v = f->toSub[f->subAt];
	if (f->subAt & 1) f->waits &= (uint8_t) ~(f->subAt == 1 ? FROM_MAIN_LOW : FROM_MAIN_HIGH);
	f->subAt++;
	nmiLine(f);
	return v;
}

// --- the Z80

static uint8_t memoryRead(uint16_t a) {
	struct ZnFm* f = the;
	if (a < 0x8000) {
		uint32_t const at = a < 0x4000 ? a : f->bank * 0x4000u + (a & 0x3FFF);
		return at < f->romSize ? f->rom[at] : 0xFF;
	}
	if (a >= 0xC000 && a < 0xE000) return f->ram[a & 0x1FFF];
	if (a >= 0xE000 && a < 0xE004) {
		chipTo(f);
		int const v = opnbRead(&f->chip, a & 3);
		if (v < 0) return znAyLoad(&f->psg, f->chip.address);
		return (uint8_t) (v | (!(a & 3) && f->clock < f->busy ? 0x80 : 0));
	}
	if (a == 0xE201) return subRead(f);
	return a == 0xE200 || a == 0xEE00 ? 0 : 0xFF;
}
static void memoryWrite(uint16_t a, uint8_t v) {
	struct ZnFm* f = the;
	if (a >= 0xC000 && a < 0xE000) {
		f->ram[a & 0x1FFF] = v;
	} else if (a >= 0xE000 && a < 0xE004) {
		chipTo(f);
		if (!opnbWrite(&f->chip, a & 3, v)) znAyStore(&f->psg, f->chip.address, v);
		if (a & 1) f->busy = f->clock + BUSY_CLOCKS;
	} else if (a == 0xE200) {
		f->subAt = v & 15;
	} else if (a == 0xE201) {
		subWrite(f, v);
	} else if (a == 0xF200) {
		f->bank = v & 7;
	}
}

#define z80 (the->cpu)
#define Z80_STEP(clocks) ((void) (the->clock += (clocks)))
#define Z80_READ(address) memoryRead(address)
#define Z80_FETCH(address) memoryRead(address)
#define Z80_WRITE(address, data) memoryWrite((address), (data))
#define Z80_IN(address) ((void) (address), (uint8_t) 0xFF)
#define Z80_OUT(address, data) ((void) (address), (void) (data))
#include "z80.inc"

static void restart(struct ZnFm* f) {  // the Z80 alone
	the = f;
	z80Power(MOSFET_NMOS);
	f->nmi = false;
}

void znfRun(struct ZnFm* f, int64_t now) {
	the = f;
	int64_t const to = (now - f->base) * Z80_UP / Z80_DOWN;
	while (f->clock < to) {
		if (f->clock >= f->chipAt + SAMPLE_CLOCKS) chipTo(f);
		bool const irq = opnbIrq(&f->chip);
		int64_t const next = f->chipAt + SAMPLE_CLOCKS, until = next < to ? next : to;
		if (f->held) {
			f->clock = until;
		} else if (f->nmi) {
			f->nmi = false;
			z80Nmi();
		} else if (irq && z80Irq(0xFF)) {
		} else if (f->cpu.halt && !irq) {
			f->clock += (until - f->clock + 3) / 4 * 4;
			f->cpu.ei = 0;
		} else {
			z80Instruction();
		}
	}
	chipTo(f);
}

void znfMix(struct ZnFm* f, int64_t now, int16_t* samples, int n) {
	znfRun(f, now);
	// (it keeps no more than a few samples behind the SPU's)
	uint32_t const most = (uint32_t) n * SPU_UP / SPU_DOWN + 40;
	if (f->made - f->taken > most) f->taken = f->made - most + 32;
	for (int i = 0; i < n * 2; i += 2) {
		if (f->made - f->taken < 3) break;
		// each of the SPU's is what went by in its time
		int64_t sums[2] = { 0, 0 };
		for (uint32_t left = SPU_UP; left;) {
			uint32_t const room = SPU_DOWN - f->part, take = left < room ? left : room;
			const int16_t* v = f->ring[f->taken & (RING - 1)];
			sums[0] += (int64_t) v[0] * take, sums[1] += (int64_t) v[1] * take;
			f->part += take, left -= take;
			if (f->part == SPU_DOWN) f->part = 0, f->taken++;
		}
		for (int k = 0; k < 2; k++) {
			int const sum = samples[i + k] + (int) (sums[k] / SPU_UP);
			samples[i + k] = (int16_t) (sum > 32767 ? 32767 : sum < -32768 ? -32768 : sum);
		}
	}
}

void znfReset(struct ZnFm* f, int64_t now) {
	the = f;
	z80Power(MOSFET_NMOS);
	opnbPower(&f->chip, true);
	znAyPower(&f->psg);
	memset(f->ram, 0, sizeof f->ram);
	f->base = now;
	f->clock = f->chipAt = f->busy = 0;
	f->rest = 0;
	f->part = f->made = f->taken = 0;
	f->psgLeft = 0;
	memset(f->psgLevel, 0, sizeof f->psgLevel);
	f->bank = 1;
	memset(f->toSub, 0, sizeof f->toSub);
	memset(f->toMain, 0, sizeof f->toMain);
	f->mainAt = f->subAt = f->waits = 0;
	f->asks = f->held = f->nmi = f->nmiLine = false;
}

struct ZnFm* znfCreate(int64_t now) {
	const struct ArcMemory *program = arcMemory("audiocpu"), *voices = arcMemory("ym2610b:adpcma");
	if (!program || program->size < 0x8000 || !voices) return NULL;
	struct ZnFm* f = calloc(1, sizeof *f);
	if (!f) return NULL;
	f->rom = program->data, f->romSize = program->size;
	f->samples.a = f->samples.b = voices->data, f->samples.aSize = f->samples.bSize = voices->size;
	znfReset(f, now);
	return f;
}
void znfDestroy(struct ZnFm* f) {
	free(f);
}

void znfState(struct ZnFm* f, struct SaveState* s, int64_t now) {
	struct { int16_t samples[KEPT][2]; uint32_t count; } left;
	memset(&left, 0, sizeof left);
	left.count = f->made - f->taken < KEPT ? f->made - f->taken : KEPT;
	for (uint32_t i = 0; i < left.count; i++) memcpy(left.samples[i], f->ring[(f->made - left.count + i) & (RING - 1)], 4);
	STATE(s, f->cpu);
	STATE(s, f->chip);
	STATE(s, f->psg);
	STATE(s, f->ram);
	STATE(s, f->base);
	STATE(s, f->clock);
	STATE(s, f->chipAt);
	STATE(s, f->busy);
	STATE(s, f->rest);
	STATE(s, f->part);
	STATE(s, f->psgLeft);
	STATE(s, f->psgLevel);
	STATE(s, f->bank);
	STATE(s, f->toSub);
	STATE(s, f->toMain);
	STATE(s, f->mainAt);
	STATE(s, f->subAt);
	STATE(s, f->waits);
	STATE(s, f->asks);
	STATE(s, f->held);
	STATE(s, f->nmi);
	STATE(s, f->nmiLine);
	STATE(s, left);
	if (!s->load || !s->data) return;
	STATE_BOOLS(&f->asks, &f->held, &f->nmi, &f->nmiLine);
	the = f;
	z80Loaded();
	opnbLoaded(&f->chip);
	f->chip.six = 1;
	znAyLoaded(&f->psg);
	f->bank &= 7;
	f->mainAt &= 15, f->subAt &= 15;
	f->part %= SPU_DOWN;
	f->psgLeft = f->psgLeft > PSG_STEP ? 0 : f->psgLeft;
	int32_t const most = 1 << 30;
	f->rest = f->rest < -most || f->rest > most ? 0 : f->rest;
	f->base = stateClamp(f->base, 0, now);
	int64_t const at = (now - f->base) * Z80_UP / Z80_DOWN;
	f->clock = stateClamp(f->clock, at - 4000000, at + 100);
	f->chipAt = stateClamp(f->chipAt, f->clock - 4000000, f->clock);
	f->busy = stateClamp(f->busy, 0, f->clock + BUSY_CLOCKS);
	f->taken = 0;
	f->made = left.count < KEPT ? left.count : KEPT;
	memcpy(f->ring, left.samples, sizeof left.samples);
}

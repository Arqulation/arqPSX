/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/znrax.h"

#include "adsp21xx.h"
#include "arcade/sets.h"
#include "psx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The board's ports and banks are as MAME's shared/rax.cpp notes them (BSD-3-Clause, see LICENSES/BSD-3-Clause-MAME.txt); the processor's own
// registers, its DMA from bytes and its serial port are by Analog Devices' manual.

enum {
	RING = 4096, KEPT = 512, SECOND = 33868800,
	// So many of its instructions take so many of the CPU's cycles: it runs two in each cycle of its 16.67 MHz
	CLOCKS = 41675, CYCLES = 42336,
	// The SPU's samples in its clocks: OUT_CLOCKS / OUT_PARTS, 756
	OUT_CLOCKS = 333400, OUT_PARTS = 441,
	BANK = 0x400000, REGISTERS = 0x3FE0, RAM_BANK = 0x2000,
};
enum {  // the registers, from 3FE0 on
	DMA_INSIDE = 0x01, DMA_OUTSIDE, DMA_CONTROL, DMA_COUNT, FLAGS, FLAGS_KIND,
	SEND1_AUTO = 0x0F, SEND1_DIVISOR = 0x11, SEND0_AUTO = 0x13, SEND0_DIVISOR = 0x15, TIMER_SCALE = 0x1B, TIMER_COUNT, TIMER_PERIOD, SYSTEM = 0x1F,
};

struct ZnRax {
	struct Adsp21 cpu;           // its clock is from base on
	int64_t base;                // the CPU's cycle at its clock 0
	int64_t dmaAt, wordAt[2], timerAt;  // when each is done; INT64_MAX: never
	int64_t outAt;               // the next of our samples, in parts of a clock
	uint32_t program[0x4000];
	uint16_t inside[0x4000], banks[4][RAM_BANK];
	uint16_t regs[32];
	uint32_t dmaNext;            // where the DMA goes on in the ROM
	uint32_t wordClocks[2];
	uint16_t in, out;
	uint8_t romBank, ramBank;
	bool waiting, taken;         // something for it to read, and nothing for the PlayStation's CPU
	bool held;                   // by a DMA that starts it again
	bool autos[2];               // whether a serial port's next word comes from memory: each has a side of its own
	int16_t left, last[2];
	// Not in the state as they are:
	int16_t ring[RING][2];
	uint32_t made, taken_;
	const uint8_t* rom;
	uint32_t romSize;
	bool log;
};

static struct ZnRax* the;  // (the processor's bus has no argument for whose it is)
static struct Adsp21Bus bus;

static void map(void) {
	memset(bus.read, 0, sizeof bus.read);
	memset(bus.write, 0, sizeof bus.write);
	for (unsigned i = 0; i < ADSP21_PAGES; i++) {
		unsigned const at = i << ADSP21_PAGE;
		bus.program[i] = the->program + at;
		if (at >= 0x3F00) continue;  // (its registers are there)
		uint16_t* const page = at < RAM_BANK && the->cpu.overlays[1] ? the->banks[the->ramBank] + at : the->inside + at;
		bus.read[i] = page, bus.write[i] = page;
	}
}

// --- its own registers

static void timerSet(bool on) {
	struct ZnRax* r = the;
	int64_t const each = (r->regs[TIMER_SCALE] & 0xFF) + 1;
	if (r->timerAt != INT64_MAX) {
		int64_t const left = (r->timerAt - r->cpu.clock) / each;
		r->regs[TIMER_COUNT] = (uint16_t) (left > 0 ? left : 0);
	}
	r->timerAt = on ? r->cpu.clock + (r->regs[TIMER_COUNT] + 1) * each : INT64_MAX;
	adsp21Stop();
}

static uint16_t registerRead(uint16_t at) {
	struct ZnRax* r = the;
	if (at < REGISTERS) return r->inside[at];
	unsigned const n = at - REGISTERS;
	if (n == FLAGS) return r->taken;
	if (n == TIMER_COUNT && r->timerAt != INT64_MAX) return (uint16_t) ((r->timerAt - r->cpu.clock) / ((r->regs[TIMER_SCALE] & 0xFF) + 1));
	return r->regs[n];
}

// From the ROM's bytes into its memory: programs, words, or bytes as a word's upper or lower half
static void dma(struct ZnRax* r) {
	static const uint8_t bytes[4] = { 3, 2, 1, 1 };
	unsigned const kind = r->regs[DMA_CONTROL] & 3, count = r->regs[DMA_COUNT];
	uint32_t from = (uint32_t) (r->regs[DMA_CONTROL] >> 8) << 14 | r->regs[DMA_OUTSIDE];
	unsigned to = r->regs[DMA_INSIDE];
	if (r->log && (r->regs[DMA_CONTROL] & 4 || (kind && r->cpu.overlays[1] && to < RAM_BANK))) {
		fprintf(stderr, "rax: dma %04x to %04x, overlay %d, at %04x\n", r->regs[DMA_CONTROL], to, r->cpu.overlays[1], r->cpu.pc);
	}
	for (unsigned i = 0; i < count && !(r->regs[DMA_CONTROL] & 4); i++, to = (to + 1) & 0x3FFF, from += bytes[kind]) {
		uint8_t b[3];
		for (unsigned k = 0; k < bytes[kind]; k++) {
			uint32_t const at = r->romBank * BANK + ((from + k) & (BANK - 1));
			b[k] = at < r->romSize ? r->rom[at] : 0xFF;
		}
		if (!kind) r->program[to] = (uint32_t) b[0] << 16 | (uint32_t) b[1] << 8 | b[2];
		else if (to < REGISTERS) r->inside[to] = (uint16_t) (kind == 1 ? b[0] << 8 | b[1] : kind == 2 ? b[0] << 8 : b[0]);
	}
	r->regs[DMA_INSIDE] = (uint16_t) to;
	r->dmaNext = from;
	// (each byte takes a cycle and as many more as it's told to wait)
	r->dmaAt = r->cpu.clock + 1 + (int64_t) count * bytes[kind] * (1 + (r->regs[FLAGS_KIND] >> 12 & 7));
	r->held = r->regs[DMA_CONTROL] & 8;
	adsp21Stop();
}

static void registerWrite(uint16_t at, uint16_t v) {
	struct ZnRax* r = the;
	if (at < REGISTERS) {
		r->inside[at] = v;
		return;
	}
	unsigned const n = at - REGISTERS;
	if (r->log && n > DMA_COUNT && n != FLAGS && r->regs[n] != v) fprintf(stderr, "rax: %04x = %04x at %04x\n", at, v, r->cpu.pc);
	bool const times = r->timerAt != INT64_MAX && (n == TIMER_COUNT || n == TIMER_SCALE);
	if (times) timerSet(false);
	switch (n) {
	case DMA_INSIDE: case DMA_OUTSIDE: v &= 0x3FFF; break;
	case DMA_CONTROL: v &= 0xFF0F; break;
	case DMA_COUNT: v &= 0x3FFF; break;
	}
	r->regs[n] = v;
	if (times) timerSet(true);
	if (n == DMA_COUNT && v) dma(r);
	if (n == SEND0_AUTO && !(v & 2)) r->autos[0] = false;
	if (n == SEND1_AUTO && !(v & 2)) r->autos[1] = false;
	if (n == SYSTEM) r->cpu.isSerial = v >> 10 & 1;
}

static unsigned autoOf(const struct ZnRax* r, unsigned port) {
	return r->regs[port ? SEND1_AUTO : SEND0_AUTO];
}

static void sent(unsigned port, uint16_t v) {
	struct ZnRax* r = the;
	if (!(r->regs[SYSTEM] & 0x1000 >> port)) return;
	r->autos[port] = autoOf(r, port) & 2;
	r->wordClocks[port] = 32 * (r->regs[port ? SEND1_DIVISOR : SEND0_DIVISOR] + 1u);
	if (r->log) {
		unsigned const n = autoOf(r, port) >> 9 & 7;
		fprintf(stderr, "rax: port %d sends %04x at %04x, auto %d, %d clocks a word, ring %04x+%04x step %d\n", port, v, r->cpu.pc, r->autos[port], r->wordClocks[port],
			r->cpu.i[n], r->cpu.l[n], r->cpu.m[(autoOf(r, port) >> 7 & 3) | (n & 4)]);
	}
	if (!port) r->left = (int16_t) v;
	r->wordAt[port] = r->cpu.clock + r->wordClocks[port];
	adsp21Stop();
}

// --- the board's

static uint16_t portRead(uint16_t at) {
	if (at == 3) {
		adsp21Irq(&the->cpu, ADSP21_IRQL0, false);
		the->waiting = false;
		return the->in;
	}
	if (the->log) fprintf(stderr, "rax: reads port %x at %04x\n", at, the->cpu.pc);
	return 0xFFFF;
}
static void portWrite(uint16_t at, uint16_t v) {
	if (at == 0) the->ramBank = v & 3, map();
	else if (at == 1) the->romBank = (uint8_t) v;
	else if (at == 3) the->out = v, the->taken = false;
	else if (the->log) fprintf(stderr, "rax: port %x = %04x at %04x\n", at, v, the->cpu.pc);
}

// --- its time

static void started(struct ZnRax* r) {
	uint8_t const is = r->cpu.is2181;
	adsp21Reset(&r->cpu);
	r->cpu.is2181 = is;
	if (r->waiting) adsp21Irq(&r->cpu, ADSP21_IRQL0, true);
	map();
}

// Our samples up to a clock; the DAC's level goes in a line from one of its own to the next
static void heard(struct ZnRax* r, int16_t left, int16_t right, int64_t length) {
	int64_t const to = r->cpu.clock * OUT_PARTS, from = to - length * OUT_PARTS;
	for (; r->outAt <= to; r->outAt += OUT_CLOCKS, r->made++) {
		int64_t const part = r->outAt > from && length ? (r->outAt - from) * 256 / (length * OUT_PARTS) : 0;
		r->ring[r->made & (RING - 1)][0] = (int16_t) (r->last[0] + (left - r->last[0]) * part / 256);
		r->ring[r->made & (RING - 1)][1] = (int16_t) (r->last[1] + (right - r->last[1]) * part / 256);
	}
	r->last[0] = left, r->last[1] = right;
}

static uint16_t dataRead(unsigned at) {
	const uint16_t* const page = bus.read[at >> ADSP21_PAGE & (ADSP21_PAGES - 1)];
	return page ? page[at & ((1 << ADSP21_PAGE) - 1)] : at < REGISTERS ? the->inside[at] : 0;
}

// A port's word has gone out, and the next one is taken. Both may take from the one ring: the left side's first, and then the right's
static void word(struct ZnRax* r, unsigned port) {
	enum Adsp21Line const line = port ? ADSP21_IRQ1 : ADSP21_SPORT0_OUT;
	uint16_t v = 0;
	bool again = true;
	if (r->autos[port]) {
		unsigned const n = autoOf(r, port) >> 9 & 7;
		uint16_t at;
		again = adsp21Auto(&r->cpu, n, (autoOf(r, port) >> 7 & 3) | (n & 4), &at);
		v = dataRead(at);
		r->wordAt[port] += r->wordClocks[port];
	} else {
		r->wordAt[port] = INT64_MAX;
	}
	if (again) adsp21Irq(&r->cpu, line, true), adsp21Irq(&r->cpu, line, false);
	if (!port) r->left = (int16_t) v;
	if (port || r->wordAt[1] == INT64_MAX) heard(r, r->left, (int16_t) v, r->wordClocks[port]);
}

void znrRun(struct ZnRax* r, int64_t now) {
	if (the != r) the = r, map();
	int64_t const to = (now - r->base) * CLOCKS / CYCLES;
	while (r->cpu.clock < to) {
		int64_t until = to;
		if (r->dmaAt < until) until = r->dmaAt;
		for (int i = 0; i < 2; i++) if (r->wordAt[i] < until) until = r->wordAt[i];
		if (r->timerAt < until) until = r->timerAt;
		if (r->held) r->cpu.clock = until > r->cpu.clock ? until : r->cpu.clock;
		else adsp21Run(&r->cpu, &bus, until);
		int64_t const is = r->cpu.clock;
		if (is >= r->dmaAt) {
			r->dmaAt = INT64_MAX;
			r->regs[DMA_COUNT] = 0;
			r->regs[DMA_OUTSIDE] = r->dmaNext & 0x3FFF;
			r->regs[DMA_CONTROL] = (uint16_t) ((r->regs[DMA_CONTROL] & 0xFF) | (r->dmaNext >> 14 & 0xFF) << 8);
			if (r->held) r->held = false, started(r);
			else adsp21Irq(&r->cpu, ADSP21_BDMA, true), adsp21Irq(&r->cpu, ADSP21_BDMA, false);
		}
		for (unsigned i = 0; i < 2; i++) if (is >= r->wordAt[i]) word(r, i);
		if (is >= r->timerAt) {
			r->timerAt += (r->regs[TIMER_PERIOD] + 1) * ((r->regs[TIMER_SCALE] & 0xFF) + 1);
			adsp21Irq(&r->cpu, ADSP21_TIMER, true), adsp21Irq(&r->cpu, ADSP21_TIMER, false);
		}
	}
	if (r->wordAt[0] == INT64_MAX && r->wordAt[1] == INT64_MAX) heard(r, 0, 0, 0);
	int64_t const whole = r->cpu.clock / CLOCKS / OUT_PARTS;
	if (whole > 0) {
		int64_t const clocks = whole * OUT_PARTS * CLOCKS;
		r->base += whole * OUT_PARTS * CYCLES;
		adsp21Frame(&r->cpu, clocks);
		r->outAt -= clocks * OUT_PARTS;
		if (r->dmaAt != INT64_MAX) r->dmaAt -= clocks;
		for (int i = 0; i < 2; i++) if (r->wordAt[i] != INT64_MAX) r->wordAt[i] -= clocks;
		if (r->timerAt != INT64_MAX) r->timerAt -= clocks;
	}
}

void znrSend(struct ZnRax* r, int64_t now, uint16_t v) {
	znrRun(r, now);
	if (r->log && r->waiting) fprintf(stderr, "rax: told %04x%s\n", v, r->waiting ? ", before it took the last" : "");
	r->in = v, r->waiting = true;
	adsp21Irq(&r->cpu, ADSP21_IRQL0, true);
}
uint16_t znrTake(struct ZnRax* r, int64_t now) {
	znrRun(r, now);
	r->taken = true;
	return r->out;
}

static int16_t clip(int32_t v) {
	return (int16_t) (v > 32767 ? 32767 : v < -32768 ? -32768 : v);
}

void znrMix(struct ZnRax* r, int64_t now, int16_t* samples, int n) {
	znrRun(r, now);
	uint32_t const most = (uint32_t) n + 40;
	if (r->made - r->taken_ > most) r->taken_ = r->made - most + 16;
	for (int i = 0; i < n && r->made != r->taken_; i++, r->taken_++) {
		for (int k = 0; k < 2; k++) samples[i * 2 + k] = clip(samples[i * 2 + k] + r->ring[r->taken_ & (RING - 1)][k]);
	}
}

// --- starting it, and what's kept

void znrReset(struct ZnRax* r, int64_t now) {
	the = r;
	adsp21Power(&r->cpu);
	r->cpu.is2181 = 1;
	r->base = now;
	r->dmaAt = r->wordAt[0] = r->wordAt[1] = r->timerAt = INT64_MAX;
	r->outAt = 0;
	memset(r->program, 0, sizeof r->program);
	memset(r->inside, 0, sizeof r->inside);
	memset(r->banks, 0, sizeof r->banks);
	memset(r->regs, 0, sizeof r->regs);
	r->regs[FLAGS_KIND] = 0x7000;
	r->dmaNext = r->wordClocks[0] = r->wordClocks[1] = 0;
	r->in = r->out = 0;
	r->romBank = r->ramBank = 0;
	r->waiting = r->held = r->autos[0] = r->autos[1] = false;
	r->taken = true;
	r->left = r->last[0] = r->last[1] = 0;
	r->made = r->taken_ = 0;
	map();
	r->regs[DMA_COUNT] = 32, r->regs[DMA_CONTROL] = 8;  // (it loads its first words by itself, and then starts)
	dma(r);
}

struct ZnRax* znrCreate(int64_t now) {
	const struct ArcMemory* rom = arcMemory("rax");
	if (!rom || !rom->size) return NULL;
	struct ZnRax* r = calloc(1, sizeof *r);
	if (!r) return NULL;
	r->rom = rom->data, r->romSize = rom->size;
	r->log = getenv("PSX_ARCLOG") != NULL;
	bus.readOther = registerRead, bus.writeOther = registerWrite, bus.sent = sent, bus.timer = timerSet;
	bus.portRead = portRead, bus.portWrite = portWrite, bus.overlaid = map;
	znrReset(r, now);
	return r;
}
void znrDestroy(struct ZnRax* r) {
	if (the == r) the = NULL;
	free(r);
}

static int64_t dueLoaded(int64_t at, int64_t clock) {
	return at == INT64_MAX ? at : stateClamp(at, clock, clock + 2 * SECOND);
}

void znrState(struct ZnRax* r, struct SaveState* s, int64_t now) {
	struct { int16_t samples[KEPT][2]; uint32_t count; } left;
	memset(&left, 0, sizeof left);
	left.count = r->made - r->taken_ < KEPT ? r->made - r->taken_ : KEPT;
	for (uint32_t i = 0; i < left.count; i++) memcpy(left.samples[i], r->ring[(r->made - left.count + i) & (RING - 1)], 4);
	STATE(s, r->cpu);
	STATE(s, r->base);
	STATE(s, r->dmaAt);
	STATE(s, r->wordAt);
	STATE(s, r->timerAt);
	STATE(s, r->outAt);
	STATE(s, r->program);
	STATE(s, r->inside);
	STATE(s, r->banks);
	STATE(s, r->regs);
	STATE(s, r->dmaNext);
	STATE(s, r->wordClocks);
	STATE(s, r->in);
	STATE(s, r->out);
	STATE(s, r->romBank);
	STATE(s, r->ramBank);
	STATE(s, r->waiting);
	STATE(s, r->taken);
	STATE(s, r->held);
	STATE(s, r->autos);
	STATE(s, r->left);
	STATE(s, r->last);
	STATE(s, left);
	if (!s->load || !s->data) return;
	STATE_BOOLS(&r->waiting);
	STATE_BOOLS(&r->taken);
	STATE_BOOLS(&r->held);
	STATE_BOOLS(&r->autos[0]);
	STATE_BOOLS(&r->autos[1]);
	adsp21Loaded(&r->cpu);
	r->cpu.is2181 = 1;
	r->ramBank &= 3;
	r->base = stateClamp(r->base, now - 20 * (int64_t) SECOND, now);
	int64_t const most = (now - r->base) * CLOCKS / CYCLES + 1000;
	r->cpu.clock = stateClamp(r->cpu.clock, 0, most);
	r->dmaAt = dueLoaded(r->dmaAt, r->cpu.clock), r->timerAt = dueLoaded(r->timerAt, r->cpu.clock);
	if (r->held && r->dmaAt == INT64_MAX) r->held = false;
	for (int i = 0; i < 2; i++) {
		r->wordAt[i] = dueLoaded(r->wordAt[i], r->cpu.clock);
		if (r->wordAt[i] != INT64_MAX && r->wordClocks[i] < 32) r->wordClocks[i] = 32;
	}
	int64_t const heardTo = r->cpu.clock * OUT_PARTS;
	r->outAt = stateClamp(r->outAt, heardTo - 400 * (int64_t) OUT_CLOCKS, heardTo + OUT_CLOCKS);
	r->taken_ = 0;
	r->made = left.count < KEPT ? left.count : KEPT;
	memcpy(r->ring, left.samples, sizeof left.samples);
	the = r;
	map();
}

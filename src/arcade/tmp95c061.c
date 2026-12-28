/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/tmp95c061.h"

#include <string.h>

// The chip's registers are as Toshiba's datasheet has them.

enum {
	TRUN = 0x20, TREG0 = 0x22, TREG1 = 0x23, T01MOD = 0x24, TREG2 = 0x26, TREG3 = 0x27, T23MOD = 0x28,
	TREG4 = 0x30, T4MOD = 0x38, TREG6 = 0x40, T5MOD = 0x48, SC0BUF = 0x50, BR0CR = 0x53, ADREG = 0x60, ADMOD = 0x6D, INTE = 0x70, INTE_END = 0x7B, DMAV = 0x7C,
};
enum Vectors { V_INT0 = 0x28, V_T0 = 0x40, V_TR4 = 0x50, V_TR6 = 0x58, V_RX0 = 0x60, V_TX0 = 0x64, V_AD = 0x70, V_TC0 = 0x74 };

// the vector of each half of the priority registers, from INTE on
static const uint8_t sources[INTE_END - INTE][2] = {
	{ 0x28, 0x70 }, { 0x2C, 0x30 }, { 0x34, 0x38 }, { 0x40, 0x44 }, { 0x48, 0x4C }, { 0x50, 0x54 }, { 0x58, 0x5C },
	{ 0x60, 0x64 }, { 0x68, 0x6C }, { 0x74, 0x78 }, { 0x7C, 0x80 },
};

static struct Tmp95* chip;
static const struct Tmp95Bus* wires;

// What a round of the program's waiting loop looks like: when its registers and all it has written are again as they were
// at a place, the rounds after it go the same way until a timer, the converter or the main CPU changes something. They're
// skipped, whole ones only, so that the clock comes out the same.
static struct {
	struct Tlcs900 cpu;
	int64_t clock;
	uint64_t written;
	uint32_t pc;
	unsigned tries;
	bool set;
} round_;
static uint64_t written;  // changes with each byte that changes, and is as before when the bytes are
static bool acted;        // something other than memory was written, or a read changed something

static uint64_t mixed(uint32_t a, uint8_t v) {
	uint64_t x = ((uint64_t) a << 8 | v) * UINT64_C(0x9E3779B97F4A7C15);
	x = (x ^ x >> 29) * UINT64_C(0xBF58476D1CE4E5B9);
	return x ^ x >> 32;
}

static void ask(unsigned vector) {
	chip->asked |= (uint64_t) 1 << vector / 4;
}

static void timer8(int n, const unsigned rates[4]) {
	// a pair: timer n and the next one, which may count the first one's ends or both as one of 16 bits
	uint8_t const mode = chip->reg[n ? T23MOD : T01MOD], *match = &chip->reg[n ? TREG2 : TREG0];
	if (mode >> 6 == 1) {
		if (!(chip->reg[TRUN] >> n & 1) || !(mode & 3)) return;
		uint16_t const end = (uint16_t) (match[0] | match[1] << 8);
		for (unsigned i = rates[(mode & 3) - 1]; i; i--) {
			chip->count[n]++;
			if (chip->count[n] == end) chip->count[n] = 0, ask(V_T0 + (unsigned) (n + 1) * 4);
		}
		return;
	}
	unsigned ends = 0;
	if (chip->reg[TRUN] >> n & 1 && mode & 3) for (unsigned i = rates[(mode & 3) - 1]; i; i--) {
		chip->count[n] = (chip->count[n] + 1) & 0xFF;
		if (chip->count[n] == match[0]) chip->count[n] = 0, ends++, ask(V_T0 + (unsigned) n * 4);
	}
	if (!(chip->reg[TRUN] >> (n + 1) & 1)) return;
	unsigned const from = mode >> 2 & 3;
	for (unsigned i = from == 0 ? ends : from == 1 ? rates[0] : from == 2 ? rates[2] : rates[3]; i; i--) {
		chip->count[n + 1] = (chip->count[n + 1] + 1) & 0xFF;
		if (chip->count[n + 1] == match[1]) chip->count[n + 1] = 0, ask(V_T0 + (unsigned) (n + 1) * 4);
	}
}
static void timer16(int n, unsigned at, unsigned mode, unsigned vector, const unsigned rates[4]) {
	if (!(chip->reg[TRUN] >> n & 1) || !(chip->reg[mode] & 3)) return;
	uint16_t const first = (uint16_t) (chip->reg[at] | chip->reg[at + 1] << 8), second = (uint16_t) (chip->reg[at + 2] | chip->reg[at + 3] << 8);
	for (unsigned i = rates[(chip->reg[mode] & 3) - 1]; i; i--) {
		chip->count[n]++;
		if (chip->count[n] == first) ask(vector);
		if (chip->count[n] == second) {
			ask(vector + 4);
			if (chip->reg[mode] & 4) chip->count[n] = 0;
		}
	}
}

// The serial line's registers and interrupts: the first's, or the second's
enum { SC1BUF = 0x54, BR1CR = 0x57, V_RX1 = 0x68, V_TX1 = 0x6C };
#define LINE_BUF (wires->second ? SC1BUF : SC0BUF)

// The clocks a byte takes on the serial line, with its start and stop bits: by its own rate generator
static uint32_t byteTime(void) {
	uint8_t const rate = chip->reg[wires->second ? BR1CR : BR0CR];
	uint32_t const divides = rate & 15 ? rate & 15 : 16;
	return (4u << (rate >> 4 & 3) * 2) * divides * 16 * 10;
}
static void nextComes(void) {
	chip->comes = wires->receive();
	chip->receives = chip->comes ? byteTime() : 0;
}
static void serial(uint32_t clocks) {
	if (!chip->receives && !chip->sends) nextComes();  // (an answer may come a while after what it answers)
	if (chip->receives) {
		if (chip->receives > clocks) chip->receives -= clocks;
		else {
			chip->received = (uint8_t) chip->comes;
			ask(wires->second ? V_RX1 : V_RX0);
			nextComes();
		}
	}
	if (chip->sends) {
		if (chip->sends > clocks) chip->sends -= clocks;
		else {
			chip->sends = 0;
			wires->send(chip->reg[LINE_BUF]);
			ask(wires->second ? V_TX1 : V_TX0);
			if (!chip->receives) nextComes();
		}
	}
}

// The timers, the converter and the serial line brought up to now
static void count(void) {
	uint32_t const clocks = (uint32_t) (chip->clock - chip->counted);
	chip->counted = chip->clock;
	if (!clocks) return;
	if (wires->send) serial(clocks);
	if (chip->reg[TRUN] & 0x80) {
		uint32_t const was = chip->prescaler, is = was + clocks;
		chip->prescaler = is & 2047;
		if (is / 8 != was / 8 && chip->reg[TRUN] & 0x3F) {
			unsigned const rates[4] = { is / 8 - was / 8, is / 32 - was / 32, is / 128 - was / 128, is / 2048 - was / 2048 };
			timer8(0, rates);
			timer8(2, rates);
			timer16(4, TREG4, T4MOD, V_TR4, rates);
			timer16(5, TREG6, T5MOD, V_TR6, rates);
		}
	}
	if (chip->converts) {
		if (chip->converts > clocks) {
			chip->converts -= clocks;
			return;
		}
		uint8_t* const mode = &chip->reg[ADMOD];
		unsigned const last = *mode & 3, first = *mode & 0x10 ? 0 : last;  // (it scans from the first one)
		for (unsigned i = first; i <= last; i++) chip->values[i] = wires->analog(i) & 0x3FF;
		*mode = (uint8_t) ((*mode & ~0x40) | 0x80);
		chip->converts = *mode & 0x20 ? *mode & 8 ? 320 : 160 : 0;
		if (chip->converts) *mode |= 0x40;
		ask(V_AD);
	}
}
// The clocks until a timer that counts every 1 << shift clocks, now at `at`, gets to `to`
static uint32_t until(unsigned shift, uint32_t at, uint32_t to, uint32_t mask) {
	uint32_t const ticks = ((to - at - 1) & mask) + 1;
	return (ticks << shift) - (chip->prescaler & ((1u << shift) - 1));
}
static void plan(void) {
	static const uint8_t shifts[4] = { 3, 5, 7, 11 };
	uint32_t next = 1u << 20;
	uint8_t const run = chip->reg[TRUN];
	if (chip->converts) next = chip->converts;
	if (chip->sends && chip->sends < next) next = chip->sends;
	if (chip->receives && chip->receives < next) next = chip->receives;
	if (wires->send && !chip->receives && !chip->sends && byteTime() < next) next = byteTime();  // (and it's asked for, a byte's time apart)
	for (int n = 0; run & 0x80 && n < 4; n++) {
		if (!(run >> n & 1)) continue;
		uint8_t const mode = chip->reg[n & 2 ? T23MOD : T01MOD], *match = &chip->reg[n & 2 ? TREG2 : TREG0];
		unsigned const from = n & 1 ? mode >> 2 & 3 : mode & 3;
		uint32_t in;
		if (mode >> 6 == 1) {
			if (n & 1 || !from) continue;
			in = until(shifts[from - 1], chip->count[n], (uint32_t) (match[0] | match[1] << 8), 0xFFFF);
		} else {
			if (!from) continue;  // (off, or the other one's ends, which are planned for there)
			in = until(shifts[n & 1 ? from == 1 ? 0 : from : from - 1], chip->count[n], match[n & 1], 0xFF);
		}
		if (in < next) next = in;
	}
	for (int n = 4; run & 0x80 && n < 6; n++) {
		const uint8_t* const match = &chip->reg[n == 4 ? TREG4 : TREG6];
		unsigned const from = chip->reg[n == 4 ? T4MOD : T5MOD] & 3;
		if (!(run >> n & 1) || !from) continue;
		for (int k = 0; k < 4; k += 2) {
			uint32_t const in = until(shifts[from - 1], chip->count[n], (uint32_t) (match[k] | match[k + 1] << 8), 0xFFFF);
			if (in < next) next = in;
		}
	}
	chip->due = chip->counted + next;
}
static inline void step(unsigned clocks) {
	chip->clock += clocks;
	if (chip->clock < chip->due) return;
	count();
	plan();
}

static uint8_t registerRead(unsigned a) {
	count();
	if (a >= ADREG && a < ADREG + 8) {
		uint16_t const v = chip->values[(a - ADREG) / 2];
		chip->reg[ADMOD] &= 0x7F;
		return (uint8_t) (a & 1 ? v >> 2 : v << 6 | 0x3F);
	}
	if (a >= INTE && a < INTE_END) {
		uint8_t v = chip->reg[a] & 0x77;
		for (int i = 0; i < 2; i++) if (chip->asked >> sources[a - INTE][i] / 4 & 1) v |= (uint8_t) (i ? 0x80 : 0x08);
		return v;
	}
	if ((wires->in && a == TMP95_PB) || (a >= ADREG && a < ADMOD && chip->reg[ADMOD] & 0x80)) acted = true;
	if (wires->in && (a == TMP95_P7 || a == TMP95_PA || a == TMP95_PB)) return wires->in(a);
	return a == LINE_BUF && wires->send ? chip->received : chip->reg[a];
}
static void registerSet(unsigned a, uint8_t v) {
	if (a == TRUN) {
		for (int i = 0; i < 6; i++) if (!(v >> i & 1)) chip->count[i] = 0;
		if (!(v & 0x80)) chip->prescaler = 0;
	}
	if (a == ADMOD) {
		uint8_t const state = chip->reg[ADMOD] & 0xC0;
		chip->reg[a] = (uint8_t) ((v & 0x3B) | state);
		if (v & 4 && !chip->converts) {
			chip->converts = v & 8 ? 320 : 160;
			chip->reg[a] = (uint8_t) ((v & 0x3B) | 0x40);
		}
		return;
	}
	if (a >= INTE && a < INTE_END) {
		for (int i = 0; i < 2; i++) if (!(v & (i ? 0x80 : 0x08))) chip->asked &= ~((uint64_t) 1 << sources[a - INTE][i] / 4);
	}
	if ((a == T4MOD || a == T5MOD) && !(v & 0x20)) {  // a 0 in CAPIN takes the count into the first capture register
		unsigned const to = a == T4MOD ? 0x34 : 0x44, n = a == T4MOD ? 4 : 5;
		chip->reg[to] = (uint8_t) chip->count[n], chip->reg[to + 1] = (uint8_t) (chip->count[n] >> 8);
		v |= 0x20;  // (it reads as 1)
	}
	chip->reg[a] = v;
	if (a == LINE_BUF && wires->send) chip->sends = byteTime();
	if (wires->out && (a == TMP95_P7 || a == TMP95_PA)) wires->out(a, v);
}

static void registerWrite(unsigned a, uint8_t v) {
	acted = true;
	count();
	registerSet(a, v);
	plan();
}

static uint8_t* memory(uint32_t a) {
	a &= 0xFFFFFF;
	if (wires->memory) return wires->memory(a);
	if (a < 0x3000) return &wires->low[a];
	return (a & 0x7FFF) >= 0x3000 ? &wires->ram[a & 0x7FFF] : NULL;
}
static uint32_t chipRead(unsigned size, uint32_t a) {
	uint32_t v = 0;
	chip->cpu.mar = a & 0xFFFFFF;
	for (unsigned i = 0; i < size; i++, a++) {
		if (!wires->wide || !i || !(a & 1)) step(4);
		const uint8_t* const at = memory(a);
		v |= (uint32_t) ((a & 0xFFFFFF) < 0x80 ? registerRead(a & 0x7F) : at ? *at : wires->read ? wires->read(a & 0xFFFFFF) : 0) << i * 8;
	}
	return v;
}
static void chipWrite(unsigned size, uint32_t a, uint32_t v) {
	chip->cpu.mar = a & 0xFFFFFF;
	chip->cpu.mdr = (uint16_t) v;
	for (unsigned i = 0; i < size; i++, a++, v >>= 8) {
		if (!wires->wide || !i || !(a & 1)) step(4);
		uint8_t* const at = memory(a);
		if ((a & 0xFFFFFF) < 0x80) registerWrite(a & 0x7F, (uint8_t) v);
		else if (at) {
			if (*at != (uint8_t) v) written += mixed(a & 0xFFFFFF, (uint8_t) v) - mixed(a & 0xFFFFFF, *at);
			*at = (uint8_t) v;
		} else if (wires->write) {
			acted = true;
			wires->write(a & 0xFFFFFF, (uint8_t) v);
		}
	}
}

#define tlcs (chip->cpu)
#define TLCS_STEP(clocks) step(clocks)
#define TLCS_WIDTH(address) ((void) (address), wires->wide ? 2 : 1)
#define TLCS_SPEED(size, address) ((void) (address), wires->wide && (size) > 1 ? 2 * (size) : 4 * (size))
#define TLCS_READ(size, address) chipRead((size), (address))
#define TLCS_WRITE(size, address, data) chipWrite((size), (address), (data))
#include "tlcs900.inc"

static bool interrupts(void) {
	unsigned best = 0, level = 0, channel = 4;
	for (unsigned i = 0; i < INTE_END - INTE; i++) for (int k = 0; k < 2; k++) {
		unsigned const vector = sources[i][k];
		if (!(chip->asked >> vector / 4 & 1)) continue;
		unsigned priority = chip->reg[INTE + i] >> k * 4 & 7, moves = 4;
		for (unsigned c = 0; c < 4; c++) if (chip->reg[DMAV + c] && (chip->reg[DMAV + c] & 0x1Fu) * 4 == vector) moves = c;
		if (moves < 4 && chip->cpu.iff <= 6) priority = 6;
		else if (moves < 4 || priority == 7) continue;
		if (priority > level || (priority && priority == level && vector < best)) level = priority, best = vector, channel = moves;
	}
	if (!level || (channel == 4 && level < chip->cpu.iff)) return false;
	chip->asked &= ~((uint64_t) 1 << best / 4);
	if (channel < 4) {
		if (tlcsDma(channel)) {
			chip->reg[DMAV + channel] = 0;
			ask(V_TC0 + channel * 4);
		}
	} else {
		tlcsInterrupt((u8) best);
		chip->cpu.iff = (uint8_t) (level + 1);
	}
	return true;
}

// At a jump backwards: skips what it can of a loop
static void skip(int64_t end) {
	uint32_t const pc = chip->cpu.pc;
	if (!round_.set || round_.pc != pc) {
		if (round_.set && ++round_.tries < 16) return;
	} else if (!acted && round_.written == written && !memcmp(&round_.cpu, &chip->cpu, sizeof chip->cpu)) {
		int64_t const each = chip->clock - round_.clock, to = chip->due < end ? chip->due : end;
		if (each > 0 && to - 1 > chip->clock) chip->clock += (to - 1 - chip->clock) / each * each;
	}
	round_.cpu = chip->cpu;
	round_.clock = chip->clock;
	round_.written = written;
	round_.pc = pc;
	round_.tries = 0;
	round_.set = true;
	acted = false;
}

static uint32_t startsAt(void) {
	if (wires->memory) {
		const uint8_t* const at = wires->memory(wires->vectors);
		return (uint32_t) (at[0] | at[1] << 8 | at[2] << 16);
	}
	return (uint32_t) (wires->ram[0x7F00] | wires->ram[0x7F01] << 8 | wires->ram[0x7F02] << 16);
}
void tmp95Power(struct Tmp95* c, const struct Tmp95Bus* bus) {
	chip = c, wires = bus;
	memset(c, 0, sizeof *c);
	tlcsPower();
	tlcsJump(startsAt());
}
void tmp95Ask(struct Tmp95* c, unsigned interrupt) {
	c->asked |= (uint64_t) 1 << interrupt / 4;
}
void tmp95Run(struct Tmp95* c, const struct Tmp95Bus* bus, int64_t end) {
	chip = c, wires = bus;
	round_.set = false;  // (the main CPU may have changed its memory)
	while (c->clock < end) {
		if (c->asked && interrupts()) c->cpu.halt = 0;
		else if (c->cpu.halt) {
			int64_t const to = c->due < end ? c->due : end;
			step(to - c->clock > 16 ? (unsigned) (to - c->clock + 15) & ~15u : 16);
		}
		else {
			uint32_t const from = c->cpu.pc;
			tlcsInstruction();
			if (c->cpu.pc < from) skip(end);
		}
	}
}
void tmp95Loaded(struct Tmp95* c, const struct Tmp95Bus* bus) {
	chip = c, wires = bus;
	c->prescaler &= 2047;
	if (c->converts > 320) c->converts = 320;
	if (c->sends > 1 << 20) c->sends = 1 << 20;
	if (c->receives > 1 << 20) c->receives = 1 << 20;
	if (c->counted > c->clock || c->counted < c->clock - (1 << 20)) c->counted = c->clock;
	if (c->due > c->counted + (1 << 20)) c->due = c->counted + (1 << 20);
	tlcsLoaded();
}

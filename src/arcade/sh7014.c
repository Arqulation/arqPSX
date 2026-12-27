/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "sh7014.h"

#include "psx.h"

#include <stdio.h>
#include <string.h>

enum { SR_T = 1, SR_S = 2, SR_Q = 0x100, SR_M = 0x200, SR_BITS = 0x3F3 };
// Its registers, from FFFF8000 on
enum {
	SMR = 0x1A0, BRR, SCR, TDR, SSR, RDR, SECOND_LINE = 0x10,
	TSTR = 0x240, TIMERS = 0x260, TIMER_SIZE = 0x20, TCR = 0, TIER = 4, TSR = 5, TCNT = 6, TGR = 8,
	IPR = 0x348, CMSTR = 0x3D0, MATCHES = 0x3D2, DMAOR = 0x6B0, DMAS = 0x6C0,
};
enum { TX_EMPTY = 0x80, TX_END = 4, ASK_TX = 0x80, TX_ON = 0x20, ASK_END = 4 };
enum { DMA_ON = 1, DMA_ENDED = 2, DMA_ASKS = 4, DMA_AUTO = 4, DMA_SENDS = 12 };
enum { V_DMA = 72, V_TIMER = 88, V_SEND = 130, V_SENT = 131, V_MATCH = 144 };

static struct Sh7014* c;
static const struct Sh7014Bus* bus;

static uint16_t get16(const uint8_t* b) {
	return (uint16_t) (b[0] << 8 | b[1]);
}
static uint32_t get32(const uint8_t* b) {
	return (uint32_t) b[0] << 24 | (uint32_t) b[1] << 16 | (uint32_t) b[2] << 8 | b[3];
}
static void put16(uint8_t* b, uint16_t v) {
	b[0] = (uint8_t) (v >> 8), b[1] = (uint8_t) v;
}
static void put32(uint8_t* b, uint32_t v) {
	put16(b, (uint16_t) (v >> 16));
	put16(b + 2, (uint16_t) v);
}

// --- interrupts

static void ask(unsigned vector) {
	c->asked[vector >> 6] |= (uint64_t) 1 << (vector & 63);
	c->check = true;
}
static void unask(unsigned vector) {
	c->asked[vector >> 6] &= ~((uint64_t) 1 << (vector & 63));
}
static unsigned levelOf(unsigned v) {
	unsigned n;  // which four bits of the priority registers, from the first one's highest
	if (v < 72) n = v - 64;
	else if (v < 88) n = 8 + (v - 72) / 4;
	else if (v < 112) n = 12 + (v - 88) / 4;
	else if (v < 136) n = 22 + (v - 128) / 4;
	else if (v < 144) n = 24;
	else if (v < 152) n = 26 + (v - 144) / 4;
	else n = 28;
	return c->io[IPR + n / 2] >> (n & 1 ? 0 : 4) & 15;
}
static void write32(uint32_t a, uint32_t v);
static uint32_t read32(uint32_t a);
static void enter(unsigned vector, unsigned level) {
	c->r[15] -= 4;
	write32(c->r[15], c->sr);
	c->r[15] -= 4;
	write32(c->r[15], c->pc);
	if (level < 16) c->sr = (c->sr & ~0xF0u) | level << 4;
	c->pc = read32(c->vbr + vector * 4);
	c->clock += 8;
}
static void interrupt(void) {
	c->check = false;
	unsigned best = 0, level = c->sr >> 4 & 15;
	for (unsigned w = 1; w < 3; w++) {
		for (uint64_t left = c->asked[w]; left; left &= left - 1) {
			unsigned const v = w * 64 + (unsigned) __builtin_ctzll(left), l = levelOf(v);
			if (l > level) best = v, level = l;
		}
	}
	if (!best) return;
	unask(best);
	c->asleep = false;
	enter(best, level);
}

// --- the parts

static void dueAt(int64_t at) {
	if (at < c->due) c->due = at;
}
static uint8_t timerShift(const uint8_t* t, int i) {  // by how much its clock is divided, 0xFF: by a pin
	static const uint8_t shifts[3][8] = {
		{ 0, 2, 4, 6, 0xFF, 0xFF, 0xFF, 0xFF }, { 0, 2, 4, 6, 0xFF, 0xFF, 8, 0xFF }, { 0, 2, 4, 6, 0xFF, 0xFF, 0xFF, 10 },
	};
	return shifts[i][t[TCR] & 7];
}
static uint32_t timerCircle(const uint8_t* t) {  // how far it counts: to the match that clears it, or all 16 bits
	unsigned const by = t[TCR] >> 5 & 3;
	return by == 1 ? get16(t + TGR) + 1u : by == 2 ? get16(t + TGR + 2) + 1u : 0x10000;
}
static void timerSet(int i) {
	struct Sh7014Timer* const t = &c->timer[i];
	uint8_t* const r = c->io + TIMERS + i * TIMER_SIZE;
	uint8_t const shift = timerShift(r, i);
	t->on = c->io[TSTR] >> i & 1 && shift != 0xFF;
	if (t->on) {
		t->at = c->clock - ((int64_t) t->count << shift);
		c->due = c->clock;
	}
}
static uint16_t timerCount(int i) {
	const struct Sh7014Timer* const t = &c->timer[i];
	const uint8_t* const r = c->io + TIMERS + i * TIMER_SIZE;
	return t->on ? (uint16_t) (((c->clock - t->at) >> timerShift(r, i)) % timerCircle(r)) : t->count;
}
static void timerStop(int i) {
	c->timer[i].count = timerCount(i);
	c->timer[i].on = false;
}
static void timerRun(int i, int64_t before) {  // what it reached since then
	struct Sh7014Timer* const t = &c->timer[i];
	uint8_t* const r = c->io + TIMERS + i * TIMER_SIZE;
	if (!t->on) return;
	uint8_t const shift = timerShift(r, i);
	int64_t const circle = timerCircle(r);
	int64_t next = INT64_MAX;
	for (int k = 0; k < (i ? 2 : 4) + 1; k++) {
		bool const end = k == (i ? 2 : 4);
		int64_t const point = end ? circle : get16(r + TGR + 2 * k) + 1;
		if ((end && circle != 0x10000) || point > circle) continue;
		int64_t const step = circle << shift, first = t->at + (point << shift);
		int64_t const turns = c->clock >= first ? (c->clock - first) / step + 1 : 0;
		int64_t const last = first + (turns - 1) * step;  // (the last time it was there)
		int64_t const soon = first + turns * step;
		int const bit = end ? 4 : k;
		if (turns && last > before) {
			r[TSR] |= (uint8_t) (1 << bit);
			if (r[TIER] & 1 << bit) ask((unsigned) (V_TIMER + 8 * i + bit));
		}
		if (r[TIER] & 1 << bit && soon < next) next = soon;
	}
	if (next != INT64_MAX) dueAt(next);
}
static void matchSet(int i) {
	struct Sh7014Timer* const t = &c->match[i];
	t->on = c->io[CMSTR + 1] >> i & 1;
	if (t->on) t->at = c->clock - ((int64_t) t->count << (3 + 2 * (c->io[MATCHES + 6 * i + 1] & 3)));
	c->due = c->clock;
}
static uint16_t matchCount(int i) {
	const struct Sh7014Timer* const t = &c->match[i];
	const uint8_t* const r = c->io + MATCHES + 6 * i;
	return t->on ? (uint16_t) (((c->clock - t->at) >> (3 + 2 * (r[1] & 3))) % (get16(r + 4) + 1)) : t->count;
}
static void matchStop(int i) {
	c->match[i].count = matchCount(i);
	c->match[i].on = false;
}
static void matchRun(int i, int64_t before) {
	struct Sh7014Timer* const t = &c->match[i];
	uint8_t* const r = c->io + MATCHES + 6 * i;
	if (!t->on) return;
	int64_t const step = (int64_t) (get16(r + 4) + 1) << (3 + 2 * (r[1] & 3));
	int64_t const turns = (c->clock - t->at) / step;
	if (turns && t->at + turns * step > before) {
		r[1] |= 0x80;
		if (r[1] & 0x40) ask((unsigned) (V_MATCH + 4 * i));
	}
	if (r[1] & 0x40) dueAt(t->at + (turns + 1) * step);
}

static uint8_t read8(uint32_t a);
static uint16_t read16(uint32_t a);
static void write8(uint32_t a, uint8_t v);
static void write16(uint32_t a, uint16_t v);

static bool dmaReady(const struct Sh7014Dma* d) {
	return (d->control & (DMA_ON | DMA_ENDED)) == DMA_ON && (c->io[DMAOR + 1] & 7) == 1;
}
static void dmaMove(struct Sh7014Dma* d) {
	unsigned const size = 1u << (d->control >> 3 & 3);
	unsigned const to = d->control >> 14 & 3, from = d->control >> 12 & 3;
	if (from == 2) d->from -= size;
	if (to == 2) d->to -= size;
	if (size == 1) write8(d->to, read8(d->from));
	else if (size == 2) write16(d->to & ~1u, read16(d->from & ~1u));
	else write32(d->to & ~3u, read32(d->from & ~3u));
	if (from == 1) d->from += size;
	if (to == 1) d->to += size;
	d->count = (d->count - 1) & 0xFFFF;
}
static void dmaEnd(int i) {
	struct Sh7014Dma* const d = &c->dma[i];
	d->doneAt = 0;
	d->control |= DMA_ENDED;
	if (d->control & DMA_ASKS) ask((unsigned) (V_DMA + 4 * i));
}
static void dmaCheck(int i) {
	struct Sh7014Dma* const d = &c->dma[i];
	if (!dmaReady(d) || d->doneAt) return;
	unsigned const by = d->control >> 8 & 15;
	if (by >= 5) return;  // (what a part asks for goes one at a time)
	// (all at once, and the end when it would be there: the program waits for it)
	int64_t n = 0;
	do dmaMove(d), n++; while (d->count);
	d->doneAt = c->clock + 2 * n;
	dueAt(d->doneAt);
}

static bool dmaSends(void) {  // the serial line wants its next byte: a channel that's there for it gives one
	for (int i = 0; i < 2; i++) {
		struct Sh7014Dma* const d = &c->dma[i];
		if ((d->control >> 8 & 15) != DMA_SENDS || !dmaReady(d)) continue;
		c->io[TDR] = read8(d->from);
		if ((d->control >> 12 & 3) == 1) d->from++;
		else if ((d->control >> 12 & 3) == 2) d->from--;
		d->count = (d->count - 1) & 0xFFFF;
		if (!d->count) dmaEnd(i);
		return true;
	}
	return false;
}
static void sendStart(void) {
	c->shifting = c->io[TDR];
	c->io[SSR] = (uint8_t) ((c->io[SSR] & ~TX_END) | TX_EMPTY);
	int64_t const n = c->clock * bus->byteDown / bus->byteUp + 1;
	c->byteAt = (n * bus->byteUp + bus->byteDown - 1) / bus->byteDown;
	if (c->byteAt <= c->clock) c->byteAt = c->clock + 1;
	dueAt(c->byteAt);
}
static void sendCheck(void) {
	uint8_t* const io = c->io;
	if (!(io[SCR] & TX_ON)) return;
	for (int i = 0; i < 2; i++) {  // (one byte on its way out and one behind it)
		if (io[SSR] & TX_EMPTY && io[SCR] & ASK_TX) {
			if (dmaSends()) io[SSR] &= (uint8_t) ~(TX_EMPTY | TX_END);
			else ask(V_SEND);
		}
		if (io[SSR] & TX_EMPTY || c->byteAt) return;
		sendStart();
	}
}

static void partsRun(int64_t before) {
	c->due = INT64_MAX;
	for (int i = 0; i < 2; i++) {
		struct Sh7014Dma* const d = &c->dma[i];
		if (d->doneAt && c->clock >= d->doneAt) dmaEnd(i);
		else if (d->doneAt) dueAt(d->doneAt);
	}
	if (c->byteAt && c->clock >= c->byteAt) {
		c->byteAt = 0;
		if (bus->sent) bus->sent(c->shifting);
		if (c->io[SSR] & TX_EMPTY) {
			sendCheck();
			if (!c->byteAt) {
				c->io[SSR] |= TX_END;
				if (c->io[SCR] & ASK_END) ask(V_SENT);
			}
		} else {
			sendStart();
			sendCheck();
		}
	} else if (c->byteAt) {
		dueAt(c->byteAt);
	}
	for (int i = 0; i < 3; i++) timerRun(i, before);
	for (int i = 0; i < 2; i++) matchRun(i, before);
}

// --- its registers

static uint8_t ioRead(unsigned a) {
	uint8_t* const io = c->io;
	if (a >= TIMERS && a < TIMERS + 3 * TIMER_SIZE && (a & 0x1E) == TCNT) {
		return (uint8_t) (timerCount((int) (a - TIMERS) / TIMER_SIZE) >> (a & 1 ? 0 : 8));
	}
	for (int i = 0; i < 2; i++) if ((a & ~1u) == MATCHES + 6u * (unsigned) i + 2) return (uint8_t) (matchCount(i) >> (a & 1 ? 0 : 8));
	if (a >= DMAS && a < DMAS + 0x20) {
		const struct Sh7014Dma* const d = &c->dma[a >> 4 & 1];
		uint32_t const v = (a & 12) == 0 ? d->from : (a & 12) == 4 ? d->to : (a & 12) == 8 ? d->count : d->control;
		return (uint8_t) (v >> 8 * (3 - (a & 3)));
	}
	return io[a];
}
// size bytes of v at a, all inside four that are aligned
static void ioWrite(unsigned a, uint32_t v, unsigned size) {
	uint8_t* const io = c->io;
	if (a >= DMAS && a < DMAS + 0x20) {
		int const i = a >> 4 & 1;
		struct Sh7014Dma* const d = &c->dma[i];
		uint32_t* const to = (a & 12) == 0 ? &d->from : (a & 12) == 4 ? &d->to : (a & 12) == 8 ? &d->count : &d->control;
		unsigned const shift = 8 * (4 - size - (a & 3));
		uint32_t const mask = (size == 4 ? 0xFFFFFFFF : (1u << 8 * size) - 1) << shift, was = *to;
		*to = (was & ~mask) | (v << shift & mask);
		if (to == &d->count) *to &= 0xFFFF;
		if (to == &d->control) {
			if (!(was & DMA_ENDED)) *to &= ~(uint32_t) DMA_ENDED;  // (which can only be cleared)
			if (!(*to & DMA_ON)) d->doneAt = 0;
			if ((*to & (DMA_ENDED | DMA_ASKS)) != (DMA_ENDED | DMA_ASKS)) unask((unsigned) (V_DMA + 4 * i));
			dmaCheck(i);
			sendCheck();
		}
		return;
	}
	for (unsigned k = 0; k < size; k++) {
		unsigned const at = a + k;
		uint8_t const b = (uint8_t) (v >> 8 * (size - 1 - k)), was = io[at];
		if (at >= TIMERS && at < TIMERS + 3 * TIMER_SIZE) {
			int const i = (int) (at - TIMERS) / TIMER_SIZE;
			unsigned const reg = at & 0x1F;
			timerStop(i);
			if (reg == TSR) io[at] = (uint8_t) (was & b);  // (a flag that's cleared takes its request back)
			else if (reg == TCNT) c->timer[i].count = (uint16_t) ((c->timer[i].count & 0xFF) | b << 8);
			else if (reg == TCNT + 1) c->timer[i].count = (uint16_t) ((c->timer[i].count & 0xFF00) | b);
			else io[at] = b;
			if (reg == TSR || reg == TIER) {
				const uint8_t* const r = io + TIMERS + i * TIMER_SIZE;
				for (int bit = 0; bit < 5; bit++) if (!(r[TSR] & r[TIER] & 1 << bit)) unask((unsigned) (V_TIMER + 8 * i + bit));
			}
			timerSet(i);
			continue;
		}
		if (at >= MATCHES && at < MATCHES + 12) {
			int const i = (int) (at - MATCHES) / 6;
			unsigned const reg = (at - MATCHES) % 6;
			matchStop(i);
			if (reg == 1) {
				io[at] = (uint8_t) ((b & 0x43) | (was & b & 0x80));
				if ((io[at] & 0xC0) != 0xC0) unask((unsigned) (V_MATCH + 4 * i));
			}
			else if (reg == 2) c->match[i].count = (uint16_t) ((c->match[i].count & 0xFF) | b << 8);
			else if (reg == 3) c->match[i].count = (uint16_t) ((c->match[i].count & 0xFF00) | b);
			else io[at] = b;
			matchSet(i);
			continue;
		}
		switch (at) {
		case SSR: case SSR + SECOND_LINE:
			io[at] = (uint8_t) ((was & b & 0xF8) | (was & 6) | (b & 1));
			if (at != SSR) io[at] |= TX_EMPTY | TX_END;  // (nothing is on the second line)
			else if (!(io[SCR] & TX_ON)) io[at] |= TX_EMPTY | TX_END;
			else if (!(io[at] & TX_EMPTY)) io[at] &= (uint8_t) ~TX_END;
			if (at == SSR) sendCheck();
			break;
		case SCR:
			io[at] = b;
			if (!(b & TX_ON)) io[SSR] |= TX_EMPTY | TX_END;
			if (!(b & ASK_TX)) unask(V_SEND);
			if (!(b & ASK_END)) unask(V_SENT);
			sendCheck();
			break;
		case TSTR:
			for (int i = 0; i < 3; i++) timerStop(i);
			io[at] = b;
			for (int i = 0; i < 3; i++) timerSet(i);
			break;
		case CMSTR + 1:
			for (int i = 0; i < 2; i++) matchStop(i);
			io[at] = b;
			for (int i = 0; i < 2; i++) matchSet(i);
			break;
		case DMAOR + 1:
			io[at] = (uint8_t) ((b & 1) | (was & b & 6));
			for (int i = 0; i < 2; i++) dmaCheck(i);
			sendCheck();
			break;
		default: io[at] = b;
		}
	}
	if (a >= IPR && a < IPR + 16) c->check = true;
	if (bus->log && a < 0x800 && !(a >= SMR && a < SMR + 0x16)) fprintf(stderr, "sh7014: %04x = %0*x\n", 0x8000 + a, (int) size * 2, v);
}

// --- its memory

static bool isRam(uint32_t a) {
	return a <= bus->ramMask;
}
static uint8_t read8(uint32_t a) {
	if (isRam(a)) return bus->ram[a];
	if (a >= 0xFFFFF000) return c->cache[a & 0xFFF];
	if (a >= 0xFFFF8000 && a < 0xFFFF8800) return ioRead(a & 0x7FF);
	return (uint8_t) (bus->read(a & ~1u) >> (a & 1 ? 0 : 8));
}
static uint16_t read16(uint32_t a) {
	a &= ~1u;
	if (isRam(a)) return get16(bus->ram + a);
	if (a >= 0xFFFFF000) return get16(c->cache + (a & 0xFFF));
	if (a >= 0xFFFF8000 && a < 0xFFFF8800) {
		uint8_t const high = ioRead(a & 0x7FF);
		return (uint16_t) (high << 8 | ioRead((a & 0x7FF) + 1));
	}
	return bus->read(a);
}
static uint32_t read32(uint32_t a) {
	a &= ~3u;
	if (isRam(a)) return get32(bus->ram + a);
	uint32_t const high = read16(a);
	return high << 16 | read16(a + 2);
}
static void write8(uint32_t a, uint8_t v) {
	if (isRam(a)) bus->ram[a] = v;
	else if (a >= 0xFFFFF000) c->cache[a & 0xFFF] = v;
	else if (a >= 0xFFFF8000 && a < 0xFFFF8800) ioWrite(a & 0x7FF, v, 1);
	else bus->write(a & ~1u, (uint16_t) (v << 8 | v), a & 1 ? 0xFF : 0xFF00);
}
static void write16(uint32_t a, uint16_t v) {
	a &= ~1u;
	if (isRam(a)) put16(bus->ram + a, v);
	else if (a >= 0xFFFFF000) put16(c->cache + (a & 0xFFF), v);
	else if (a >= 0xFFFF8000 && a < 0xFFFF8800) ioWrite(a & 0x7FF, v, 2);
	else bus->write(a, v, 0xFFFF);
}
static void write32(uint32_t a, uint32_t v) {
	a &= ~3u;
	if (isRam(a)) put32(bus->ram + a, v);
	else if (a >= 0xFFFFF000) put32(c->cache + (a & 0xFFF), v);
	else if (a >= 0xFFFF8000 && a < 0xFFFF8800) ioWrite(a & 0x7FF, v, 4);
	else bus->write(a, (uint16_t) (v >> 16), 0xFFFF), bus->write(a + 2, (uint16_t) v, 0xFFFF);
}

// --- its instructions

static void setT(bool on) {
	c->sr = (c->sr & ~1u) | on;
}
static void step(void);
static void branch(uint32_t to) {  // after the instruction behind it
	step();
	c->pc = to;
	c->clock++;
}
static void divide1(uint32_t* n, uint32_t m) {
	bool const oldQ = c->sr & SR_Q, M = c->sr & SR_M;
	bool const top = *n >> 31;
	*n = *n << 1 | (c->sr & SR_T);
	uint32_t const was = *n;
	bool const same = oldQ == M;
	*n = same ? was - m : was + m;
	bool const over = same ? *n > was : *n < was;
	bool const q = top ^ over ^ M;
	c->sr = (c->sr & ~(uint32_t) (SR_Q | SR_T)) | (q ? SR_Q : 0) | (q == M);
}
static void accumulate(int64_t by) {
	int64_t const sum = (int64_t) ((uint64_t) c->mach << 32 | c->macl);
	int64_t v = (int64_t) ((uint64_t) sum + (uint64_t) by);
	if (c->sr & SR_S) {  // (48 bits, and no farther)
		int64_t const top = ((int64_t) 1 << 47) - 1;
		if (v > top) v = top;
		if (v < -top - 1) v = -top - 1;
	}
	c->mach = (uint32_t) (v >> 32), c->macl = (uint32_t) v;
}
static void bad(uint16_t op) {
	if (bus->log) fprintf(stderr, "sh7014: %04x at %08x isn't an instruction\n", op, c->pc - 2);
	c->pc -= 2;
	enter(4, 16);
}

static void step(void) {
	uint32_t* const r = c->r;
	uint16_t const op = read16(c->pc);
	unsigned const n = op >> 8 & 15, m = op >> 4 & 15, d = op & 15;
	c->pc += 2;
	c->clock++;
	switch (op >> 12) {
	case 0x0:
		switch (d) {
		case 0x2:
			if (m > 2) goto unknown;
			r[n] = m == 0 ? c->sr : m == 1 ? c->gbr : c->vbr;
			return;
		case 0x3:
			if (m == 0) c->pr = c->pc + 2, branch(c->pc + 2 + r[n]);        // BSRF
			else if (m == 2) branch(c->pc + 2 + r[n]);                          // BRAF
			else goto unknown;
			return;
		case 0x4: write8(r[0] + r[n], (uint8_t) r[m]); return;
		case 0x5: write16(r[0] + r[n], (uint16_t) r[m]); return;
		case 0x6: write32(r[0] + r[n], r[m]); return;
		case 0x7: c->macl = r[n] * r[m]; c->clock++; return;
		case 0x8:
			if (m == 0) setT(false);
			else if (m == 1) setT(true);
			else if (m == 2) c->mach = c->macl = 0;
			else goto unknown;
			return;
		case 0x9:
			if (m == 1) c->sr &= ~(uint32_t) (SR_Q | SR_M | SR_T);
			else if (m == 2) r[n] = c->sr & SR_T;
			else if (m) goto unknown;
			return;
		case 0xA:
			if (m > 2) goto unknown;
			r[n] = m == 0 ? c->mach : m == 1 ? c->macl : c->pr;
			return;
		case 0xB:
			if (m == 0) {
				branch(c->pr);
			} else if (m == 1) {
				c->asleep = true;
			} else if (m == 2) {
				uint32_t const to = read32(r[15]), sr = read32(r[15] + 4) & SR_BITS;
				r[15] += 8;
				branch(to);
				c->sr = sr;
				c->clock += 2;
				c->check = true;
			} else {
				goto unknown;
			}
			return;
		case 0xC: r[n] = (uint32_t) (int8_t) read8(r[0] + r[m]); return;
		case 0xD: r[n] = (uint32_t) (int16_t) read16(r[0] + r[m]); return;
		case 0xE: r[n] = read32(r[0] + r[m]); return;
		case 0xF: {
			int32_t const a = (int32_t) read32(r[n]);
			r[n] += 4;
			int32_t const b = (int32_t) read32(r[m]);
			r[m] += 4;
			accumulate((int64_t) a * b);
			c->clock += 2;
			return;
		}
		}
		goto unknown;
	case 0x1: write32(r[n] + d * 4, r[m]); return;
	case 0x2:
		switch (d) {
		case 0x0: write8(r[n], (uint8_t) r[m]); return;
		case 0x1: write16(r[n], (uint16_t) r[m]); return;
		case 0x2: write32(r[n], r[m]); return;
		case 0x4: { uint32_t const v = r[m]; r[n]--; write8(r[n], (uint8_t) v); return; }
		case 0x5: { uint32_t const v = r[m]; r[n] -= 2; write16(r[n], (uint16_t) v); return; }
		case 0x6: { uint32_t const v = r[m]; r[n] -= 4; write32(r[n], v); return; }
		case 0x7: {
			bool const q = r[n] >> 31, M = r[m] >> 31;
			c->sr = (c->sr & ~(uint32_t) (SR_Q | SR_M | SR_T)) | (q ? SR_Q : 0) | (M ? SR_M : 0) | (q != M);
			return;
		}
		case 0x8: setT(!(r[n] & r[m])); return;
		case 0x9: r[n] &= r[m]; return;
		case 0xA: r[n] ^= r[m]; return;
		case 0xB: r[n] |= r[m]; return;
		case 0xC: {
			uint32_t const x = r[n] ^ r[m];
			setT(!(x & 0xFF) || !(x & 0xFF00) || !(x & 0xFF0000) || !(x & 0xFF000000));
			return;
		}
		case 0xD: r[n] = r[n] >> 16 | r[m] << 16; return;
		case 0xE: c->macl = (r[n] & 0xFFFF) * (r[m] & 0xFFFF); return;
		case 0xF: c->macl = (uint32_t) ((int32_t) (int16_t) r[n] * (int16_t) r[m]); return;
		}
		goto unknown;
	case 0x3:
		switch (d) {
		case 0x0: setT(r[n] == r[m]); return;
		case 0x2: setT(r[n] >= r[m]); return;
		case 0x3: setT((int32_t) r[n] >= (int32_t) r[m]); return;
		case 0x4: divide1(&r[n], r[m]); return;
		case 0x5: { uint64_t const v = (uint64_t) r[n] * r[m]; c->mach = (uint32_t) (v >> 32), c->macl = (uint32_t) v; c->clock++; return; }
		case 0x6: setT(r[n] > r[m]); return;
		case 0x7: setT((int32_t) r[n] > (int32_t) r[m]); return;
		case 0x8: r[n] -= r[m]; return;
		case 0xA: { uint64_t const v = (uint64_t) r[n] - r[m] - (c->sr & 1); r[n] = (uint32_t) v; setT(v >> 63); return; }
		case 0xB: { int64_t const v = (int64_t) (int32_t) r[n] - (int32_t) r[m]; r[n] = (uint32_t) v; setT(v != (int32_t) v); return; }
		case 0xC: r[n] += r[m]; return;
		case 0xD: { int64_t const v = (int64_t) (int32_t) r[n] * (int32_t) r[m]; c->mach = (uint32_t) ((uint64_t) v >> 32), c->macl = (uint32_t) v; c->clock++; return; }
		case 0xE: { uint64_t const v = (uint64_t) r[n] + r[m] + (c->sr & 1); r[n] = (uint32_t) v; setT(v >> 32); return; }
		case 0xF: { int64_t const v = (int64_t) (int32_t) r[n] + (int32_t) r[m]; r[n] = (uint32_t) v; setT(v != (int32_t) v); return; }
		}
		goto unknown;
	case 0x4:
		if (d == 0xF) {
			int16_t const a = (int16_t) read16(r[n]);
			r[n] += 2;
			int16_t const b = (int16_t) read16(r[m]);
			r[m] += 2;
			int32_t const by = (int32_t) a * b;
			if (c->sr & SR_S) {
				int64_t const v = (int64_t) (int32_t) c->macl + by;
				if (v != (int32_t) v) c->mach |= 1;
				c->macl = v > INT32_MAX ? 0x7FFFFFFF : v < INT32_MIN ? 0x80000000 : (uint32_t) v;
			} else {
				accumulate(by);
			}
			c->clock += 2;
			return;
		}
		switch (op & 0xFF) {
		case 0x00: case 0x20: setT(r[n] >> 31); r[n] <<= 1; return;
		case 0x01: setT(r[n] & 1); r[n] >>= 1; return;
		case 0x21: setT(r[n] & 1); r[n] = (uint32_t) ((int32_t) r[n] >> 1); return;
		case 0x04: setT(r[n] >> 31); r[n] = r[n] << 1 | r[n] >> 31; return;
		case 0x05: setT(r[n] & 1); r[n] = r[n] >> 1 | r[n] << 31; return;
		case 0x24: { bool const t = r[n] >> 31; r[n] = r[n] << 1 | (c->sr & 1); setT(t); return; }
		case 0x25: { bool const t = r[n] & 1; r[n] = r[n] >> 1 | c->sr << 31; setT(t); return; }
		case 0x08: r[n] <<= 2; return;
		case 0x18: r[n] <<= 8; return;
		case 0x28: r[n] <<= 16; return;
		case 0x09: r[n] >>= 2; return;
		case 0x19: r[n] >>= 8; return;
		case 0x29: r[n] >>= 16; return;
		case 0x10: r[n]--; setT(!r[n]); return;
		case 0x11: setT((int32_t) r[n] >= 0); return;
		case 0x15: setT((int32_t) r[n] > 0); return;
		case 0x0B: { uint32_t const to = r[n]; c->pr = c->pc + 2; branch(to); return; }
		case 0x2B: branch(r[n]); return;
		case 0x1B: { uint8_t const v = read8(r[n]); setT(!v); write8(r[n], v | 0x80); c->clock += 3; return; }
		case 0x0E: c->sr = r[n] & SR_BITS; c->check = true; return;
		case 0x1E: c->gbr = r[n]; return;
		case 0x2E: c->vbr = r[n]; return;
		case 0x0A: c->mach = r[n]; return;
		case 0x1A: c->macl = r[n]; return;
		case 0x2A: c->pr = r[n]; return;
		case 0x07: c->sr = read32(r[n]) & SR_BITS; r[n] += 4; c->check = true; c->clock += 2; return;
		case 0x17: c->gbr = read32(r[n]); r[n] += 4; c->clock += 2; return;
		case 0x27: c->vbr = read32(r[n]); r[n] += 4; c->clock += 2; return;
		case 0x06: c->mach = read32(r[n]); r[n] += 4; return;
		case 0x16: c->macl = read32(r[n]); r[n] += 4; return;
		case 0x26: c->pr = read32(r[n]); r[n] += 4; return;
		case 0x03: r[n] -= 4; write32(r[n], c->sr); c->clock++; return;
		case 0x13: r[n] -= 4; write32(r[n], c->gbr); c->clock++; return;
		case 0x23: r[n] -= 4; write32(r[n], c->vbr); c->clock++; return;
		case 0x02: r[n] -= 4; write32(r[n], c->mach); return;
		case 0x12: r[n] -= 4; write32(r[n], c->macl); return;
		case 0x22: r[n] -= 4; write32(r[n], c->pr); return;
		}
		goto unknown;
	case 0x5: r[n] = read32(r[m] + d * 4); return;
	case 0x6:
		switch (d) {
		case 0x0: r[n] = (uint32_t) (int8_t) read8(r[m]); return;
		case 0x1: r[n] = (uint32_t) (int16_t) read16(r[m]); return;
		case 0x2: r[n] = read32(r[m]); return;
		case 0x3: r[n] = r[m]; return;
		case 0x4: { uint32_t const v = (uint32_t) (int8_t) read8(r[m]); r[m]++; r[n] = v; return; }
		case 0x5: { uint32_t const v = (uint32_t) (int16_t) read16(r[m]); r[m] += 2; r[n] = v; return; }
		case 0x6: { uint32_t const v = read32(r[m]); r[m] += 4; r[n] = v; return; }
		case 0x7: r[n] = ~r[m]; return;
		case 0x8: r[n] = (r[m] & 0xFFFF0000) | (r[m] & 0xFF) << 8 | (r[m] >> 8 & 0xFF); return;
		case 0x9: r[n] = r[m] << 16 | r[m] >> 16; return;
		case 0xA: { uint64_t const v = (uint64_t) 0 - r[m] - (c->sr & 1); r[n] = (uint32_t) v; setT(v >> 63); return; }
		case 0xB: r[n] = 0 - r[m]; return;
		case 0xC: r[n] = (uint8_t) r[m]; return;
		case 0xD: r[n] = (uint16_t) r[m]; return;
		case 0xE: r[n] = (uint32_t) (int8_t) r[m]; return;
		default: r[n] = (uint32_t) (int16_t) r[m]; return;
		}
	case 0x7: r[n] += (uint32_t) (int8_t) op; return;
	case 0x8: {
		uint32_t const to = c->pc + 2 + (uint32_t) ((int32_t) (int8_t) op * 2);
		switch (n) {
		case 0x0: write8(r[m] + d, (uint8_t) r[0]); return;
		case 0x1: write16(r[m] + d * 2, (uint16_t) r[0]); return;
		case 0x4: r[0] = (uint32_t) (int8_t) read8(r[m] + d); return;
		case 0x5: r[0] = (uint32_t) (int16_t) read16(r[m] + d * 2); return;
		case 0x8: setT(r[0] == (uint32_t) (int8_t) op); return;
		case 0x9: if (c->sr & 1) c->pc = to, c->clock += 2; return;
		case 0xB: if (!(c->sr & 1)) c->pc = to, c->clock += 2; return;
		case 0xD: if (c->sr & 1) branch(to); return;
		case 0xF: if (!(c->sr & 1)) branch(to); return;
		}
		goto unknown;
	}
	case 0x9: r[n] = (uint32_t) (int16_t) read16(c->pc + 2 + (op & 0xFFu) * 2); return;
	case 0xA: branch(c->pc + 2 + (uint32_t) ((int32_t) ((uint32_t) op << 20) >> 19)); return;
	case 0xB: c->pr = c->pc + 2; branch(c->pc + 2 + (uint32_t) ((int32_t) ((uint32_t) op << 20) >> 19)); return;
	case 0xC: {
		uint32_t const v = op & 0xFF;
		switch (n) {
		case 0x0: write8(c->gbr + v, (uint8_t) r[0]); return;
		case 0x1: write16(c->gbr + v * 2, (uint16_t) r[0]); return;
		case 0x2: write32(c->gbr + v * 4, r[0]); return;
		case 0x3: enter(v, 16); return;
		case 0x4: r[0] = (uint32_t) (int8_t) read8(c->gbr + v); return;
		case 0x5: r[0] = (uint32_t) (int16_t) read16(c->gbr + v * 2); return;
		case 0x6: r[0] = read32(c->gbr + v * 4); return;
		case 0x7: r[0] = ((c->pc + 2) & ~3u) + v * 4; return;
		case 0x8: setT(!(r[0] & v)); return;
		case 0x9: r[0] &= v; return;
		case 0xA: r[0] ^= v; return;
		case 0xB: r[0] |= v; return;
		}
		uint32_t const a = c->gbr + r[0];
		uint8_t const b = read8(a);
		c->clock += 2;
		if (n == 0xC) setT(!(b & v));
		else write8(a, (uint8_t) (n == 0xD ? b & v : n == 0xE ? b ^ v : b | v));
		return;
	}
	case 0xD: r[n] = read32(((c->pc + 2) & ~3u) + (op & 0xFFu) * 4); return;
	case 0xE: r[n] = (uint32_t) (int8_t) op; return;
	}
unknown:
	bad(op);
}

void sh7014Power(struct Sh7014* chip, const struct Sh7014Bus* b) {
	c = chip, bus = b;
	int64_t const clock = c->clock;
	static uint8_t kept[sizeof c->cache];
	memcpy(kept, c->cache, sizeof kept);  // (its own RAM outlives a reset: a second start finds its handlers there)
	memset(c, 0, sizeof *c);
	memcpy(c->cache, kept, sizeof kept);
	c->clock = clock;
	c->io[SSR] = c->io[SSR + SECOND_LINE] = TX_EMPTY | TX_END;
	c->io[BRR] = c->io[TDR] = 0xFF;
	c->io[MATCHES + 4] = c->io[MATCHES + 5] = c->io[MATCHES + 10] = c->io[MATCHES + 11] = 0xFF;
	c->sr = 0xF0;
	c->due = INT64_MAX;
	c->pc = read32(0);
	c->r[15] = read32(4);
}
void sh7014Run(struct Sh7014* chip, const struct Sh7014Bus* b, int64_t until) {
	c = chip, bus = b;
	int64_t before = c->clock;
	while (c->clock < until) {
		if (c->clock >= c->due) {
			partsRun(before);
			before = c->clock;
		}
		if (c->check) interrupt();
		if (c->asleep) {
			c->clock = c->due < until ? c->due > c->clock ? c->due : c->clock : until;
			continue;
		}
		step();
	}
	if (c->clock >= c->due) partsRun(before);
}

void sh7014State(struct Sh7014* chip, struct SaveState* s) {
	STATE(s, *chip);
}
void sh7014Loaded(struct Sh7014* chip) {
	STATE_BOOLS(&chip->asleep, &chip->check, &chip->timer[0].on, &chip->timer[1].on, &chip->timer[2].on, &chip->match[0].on, &chip->match[1].on);
	chip->sr &= SR_BITS;
	for (int i = 0; i < 3; i++) if (timerShift(chip->io + TIMERS + i * TIMER_SIZE, i) == 0xFF) chip->timer[i].on = false;
	for (int i = 0; i < 2; i++) chip->dma[i].count &= 0xFFFF;
	if (chip->clock < 0) chip->clock = 0;
	if (chip->due < 0) chip->due = 0;  // (kept: a state saved again is then the same)
}

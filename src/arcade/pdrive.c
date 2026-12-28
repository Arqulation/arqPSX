/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/pdrive.h"

#include "psx.h"

#include <stdio.h>
#include <string.h>

// The pad it moves is the cabinet's, not the board's: nothing says how far it goes or where its sensors are, so those are
// ours. It runs on a track between the back and the front, where the two switches are. Two of the timed sensors see it
// pass on the way, so the time each is covered is how fast it went. A punch at the front sends it flying back; the
// motor takes it the other way again.
enum {
	ONE = 256,                                       // a step, in the pad's units
	TRAVEL = 1600 * ONE,                             // back to front (the game gives up after about 1800 steps)
	END = 4 * ONE,                                   // how near an end its switch closes
	PASS_A = 900 * ONE, PASS_B = 1150 * ONE,         // where the sensors are, the third and fourth
	PASS_C = 1250 * ONE, PASS_D = 1420 * ONE,        // (and the first and second)
	FLAG = PDRIVE_FLAG * ONE,                        // and how long a stretch of the pad covers one
	TICK = PDRIVE_TICK,                              // the clocks a flying pad takes for its speed's worth of the track
};
static const int32_t marks[] = { END, PASS_A, PASS_A + FLAG, PASS_B, PASS_B + FLAG, PASS_C, PASS_C + FLAG, PASS_D, PASS_D + FLAG, TRAVEL - END };

static int64_t flightEnds(const struct PDrive* d) {  // the time it next passes a mark, or reaches the back
	int32_t below = 0;
	for (unsigned i = 0; i < sizeof marks / sizeof *marks; i++) if (marks[i] < d->pad && marks[i] > below) below = marks[i];
	return d->flewAt + ((int64_t) (d->pad - below) + d->speed - 1) / d->speed * TICK;
}

// (the chip's calls have no argument for whose they are: the one board there is)
static struct PDrive* now;

static uint8_t pdIn(enum H8Port port) {
	if (port == H8_P7) return (uint8_t) ~(now->switches & 0x0F);
	if (port == H8_PA) return (uint8_t) (~now->covered << 4 | 0x0F);
	return 0xFF;
}
static void pdOut(enum H8Port port, uint8_t v) {
	if (port == H8_PA) now->portA = v;
}
static uint8_t pdRead(uint32_t at) {
	(void) at;
	return 0xFF;
}
static void pdWrite(uint32_t at, uint8_t v) {
	(void) at, (void) v;
}
static void txTo(struct PDrive* d, int64_t t) {  // the bits whose middles have gone by
	while (d->txStart && d->txStart + (int64_t) d->txBit * PDRIVE_BIT + PDRIVE_BIT / 2 <= t) {
		if (d->txBit <= 8) {
			if (d->txBit) d->txByte = (uint8_t) (d->txByte >> 1 | (d->tx ? 0x80 : 0));
			d->txBit++;
			continue;
		}
		if (d->tx && d->outCount < PDRIVE_QUEUE) d->out[(d->outHead + d->outCount++) % PDRIVE_QUEUE] = d->txByte;
		if (d->log) fprintf(stderr, "pdrive> %02x  steps %d\n", d->txByte, d->pad / ONE);
		d->txStart = 0;
	}
}
static void pdSent(unsigned serial, bool level) {
	struct PDrive* const d = now;
	if (serial) return;
	txTo(d, d->chip.clock);
	if (!d->txStart && d->tx && !level) d->txStart = d->chip.clock, d->txBit = 0, d->txByte = 0;
	d->tx = level;
}
static void padShown(struct PDrive* d, const struct H8Bus* b);
static struct H8Bus running;  // (the chip keeps a pointer to its bus while it runs)
static void pdTimer(unsigned timer, unsigned which, bool level) {
	if (timer != 0 || which != 1 || !level || now->speed) return;
	int32_t const to = now->pad + (now->portA & 4 ? -ONE : ONE);  // (the game's minus is to the front)
	now->pad = to < 0 ? 0 : to > TRAVEL ? TRAVEL : to;
	padShown(now, &running);
}
static const struct H8Bus bus = { .read = pdRead, .write = pdWrite, .in = pdIn, .out = pdOut, .sent = pdSent, .timerOut = pdTimer };

static const struct H8Bus* busOf(const struct PDrive* d) {
	running = bus;
	running.rom = d->rom, running.romMask = d->romSize - 1;
	return &running;
}
static void sensorsShown(struct PDrive* d, const struct H8Bus* b) {
	for (unsigned i = 0; i < 4; i++) h8TimerPin(&d->chip, b, 1 + i / 2, i & 1, !(d->covered >> i & 1));
}
static void padShown(struct PDrive* d, const struct H8Bus* b) {  // its switches and sensors, from where it is
	int32_t const at = d->pad;
	d->switches = (uint8_t) ((at >= TRAVEL - END) | (at <= END) << 1);
	uint8_t const covered = (uint8_t) ((at >= PASS_C && at < PASS_C + FLAG) | (at >= PASS_D && at < PASS_D + FLAG) << 1 | (at >= PASS_A && at < PASS_A + FLAG) << 2 | (at >= PASS_B && at < PASS_B + FLAG) << 3);
	if (covered != d->covered) {
		d->covered = covered;
		sensorsShown(d, b);
	}
}

void pdrivePower(struct PDrive* d) {
	memset(d, 0, offsetof(struct PDrive, rom));
	d->tx = true;
	now = d;
	h8Power(&d->chip, H8_3002);
	const struct H8Bus* const b = busOf(d);
	sensorsShown(d, b);
	padShown(d, b);
}
void pdriveRun(struct PDrive* d, int64_t until) {
	now = d;
	const struct H8Bus* const b = busOf(d);
	while (d->chip.clock < until) {
		int64_t to = until;
		if (d->inCount) {
			int64_t const edge = d->lineAt + (int64_t) d->lineBit * PDRIVE_BIT;
			if (edge <= d->chip.clock) {
				uint8_t const v = d->in[d->inHead];
				h8Line(&d->chip, 0, d->lineBit == 0 ? false : d->lineBit <= 8 ? v >> (d->lineBit - 1) & 1 : true);
				if (++d->lineBit == 10) {
					d->inHead = (uint16_t) ((d->inHead + 1) % PDRIVE_QUEUE), d->inCount--;
					d->lineBit = 0, d->lineAt = edge + PDRIVE_BIT;
				}
				continue;
			}
			if (edge < to) to = edge;
		}
		if (d->speed) {
			int64_t const mark = flightEnds(d);
			if (mark < to) to = mark;
		}
		h8Run(&d->chip, b, to);
		txTo(d, d->chip.clock);
		if (d->speed) {  // in flight, until it's stopped at the back
			int64_t const ticks = (d->chip.clock - d->flewAt) / TICK;
			d->flewAt += ticks * TICK;
			int64_t const at = d->pad - ticks * d->speed;
			if (d->pad >= PASS_B && at < PASS_B) d->speed -= d->speed / 16;  // (slowing as it goes, past the fourth)
			d->pad = at <= 0 ? 0 : (int32_t) at;
			if (!d->pad) d->speed = 0;
			padShown(d, b);
		}
	}
}
void pdriveSend(struct PDrive* d, uint8_t v) {
	if (d->log) fprintf(stderr, "pdrive< %02x\n", v);
	if (d->inCount >= PDRIVE_QUEUE) return;
	if (!d->inCount) d->lineAt = d->chip.clock, d->lineBit = 0;
	d->in[(d->inHead + d->inCount++) % PDRIVE_QUEUE] = v;
}
uint16_t pdriveTake(struct PDrive* d) {
	if (!d->outCount) return 0;
	uint8_t const v = d->out[d->outHead];
	d->outHead = (uint16_t) ((d->outHead + 1) % PDRIVE_QUEUE), d->outCount--;
	return 0x100 | v;
}
void pdrivePunch(struct PDrive* d, int32_t speed) {
	if (d->pad >= TRAVEL - END && !d->speed && speed > 0) d->speed = speed, d->flewAt = d->chip.clock;  // (only where the player can reach it)
}
void pdriveState(struct PDrive* d, struct SaveState* s) {
	stateBytes(s, d, offsetof(struct PDrive, rom));
	if (!s->load || !s->data) return;
	STATE_BOOLS(&d->tx);
	d->inHead %= PDRIVE_QUEUE, d->outHead %= PDRIVE_QUEUE;
	if (d->inCount > PDRIVE_QUEUE) d->inCount = 0;
	if (d->outCount > PDRIVE_QUEUE) d->outCount = 0;
	if (d->lineBit > 9) d->lineBit = 0;
	if (d->txBit > 9) d->txStart = 0;
	if (d->inCount) d->lineAt = stateClamp(d->lineAt, d->chip.clock - 10 * PDRIVE_BIT, d->chip.clock + 10 * PDRIVE_BIT);  // (else it's next set)
	d->pad = stateClamp(d->pad, 0, TRAVEL);
	if (d->speed < 0) d->speed = 0;
	if (d->speed) d->flewAt = stateClamp(d->flewAt, d->chip.clock - TICK, d->chip.clock);
	if (d->txStart) d->txStart = stateClamp(d->txStart, d->chip.clock - 10 * PDRIVE_BIT, d->chip.clock);
	h8Loaded(&d->chip, H8_3002);
}

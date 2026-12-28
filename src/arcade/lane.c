/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/lane.h"

#include "psx.h"

#include <stdio.h>
#include <string.h>

// The lane, the ball and the ball return are the cabinet's, not the board's: nothing says how big they are, so those
// are ours, but for where the four slanted beams lie, which the board's sums give. Along the lane (z, from where the
// ball leaves the hand) and across it (y, from its middle), in 1/256 mm: the beams cross in pairs at the middle, 3 with 4
// near the player and 1 with 2 further on; each beam's z moves by 43/256 of y, one way or the other.
enum {
	MM = 256,
	NEAR = 125 * MM, APART = 35942,                  // the first pair, and the second this far beyond (140.4 mm, from the sums)
	SLANT = 43,                                      // in 256ths
	FIFTH = 60 * MM, SEVENTH = NEAR + APART + 500 * MM,  // sensor 5 across the lane, and 7 where the ball comes in
	BALL = 55 * MM,                                  // half the ball: how far from a beam's line it breaks it
	CLOCK = 14745600,
	CAM_TURN = CLOCK * 6 / 5, CAM_SWITCH = CAM_TURN / 10, CAM_LIFT = CAM_TURN / 2,  // a turn, its switch, where it takes the ball up
	BACK = CLOCK * 3 / 2,                            // the ball's way back to the player
};
enum { BEAMS = 6 };
static const int8_t beamWay[BEAMS] = { -1, 1, -1, 1, 0, 0 };  // sensors 1 to 4, then 5 and 7
static const int32_t beamAt[BEAMS] = { NEAR + APART, NEAR + APART, NEAR, NEAR, FIFTH, SEVENTH };

// (the chip's calls have no argument for whose they are: the one board there is)
static struct Lane* now;

static int64_t crossing(const struct Lane* d, unsigned i) {  // where along the lane the ball's middle crosses beam i
	int64_t const way = beamWay[i] * SLANT, z = beamAt[i];
	if (!way) return z;
	// its path is y = aim + drift (z - NEAR) / 256, and the beam's z = at + way y / 256
	return (z * 65536 + way * ((int64_t) d->aim * 256 - (int64_t) d->drift * NEAR)) / (65536 - way * d->drift);
}
static int64_t when(const struct Lane* d, int64_t z) {  // the clock at which the ball's middle is at z
	return d->throwAt + (z > 0 ? z : 0) * CLOCK / ((int64_t) MM * d->speed);
}
static int64_t laneShown(struct Lane* d) {  // its pins from where all is, and when they next change
	int64_t const t = d->chip.clock;
	int64_t next = INT64_MAX;
	uint8_t b = 0x0F, p7 = 0xFF, a = 0xFF;
	if (d->ball == LANE_ROLLING) {
		for (unsigned i = 0; i < BEAMS; i++) {
			int64_t const z = crossing(d, i), on = when(d, z - BALL), off = when(d, z + BALL);
			if (t >= on && t < off) {
				if (i < 4) b &= (uint8_t) ~(8 >> i);
				else if (i == 4) a &= 0xBF;
				else p7 &= 0xEF;
			}
			if (on > t && on < next) next = on;
			if (off > t && off < next) next = off;
		}
		if (next == INT64_MAX) d->ball = LANE_INSIDE;  // (past the last)
	}
	if (d->cam < CAM_SWITCH) p7 &= 0xDF;
	if (d->ball == LANE_BACK && d->ballAt > t && d->ballAt < next) next = d->ballAt;
	d->portB = (uint8_t) (0xF0 | b), d->port7 = p7, d->portA = a;
	return next;
}
static int camWay(const struct Lane* d) {
	return (d->motor & 0x30) == 0x20 ? 1 : (d->motor & 0x30) == 0x10 ? -1 : 0;
}
static int64_t camNext(const struct Lane* d) {  // when the cam next passes its switch's edge or where it lifts
	int const way = camWay(d);
	if (!way) return INT64_MAX;
	int32_t const marks[3] = { 0, CAM_SWITCH, CAM_LIFT };
	int64_t best = INT64_MAX;
	for (unsigned i = 0; i < 3; i++) {
		int64_t const ahead = way > 0 ? (marks[i] - d->cam + CAM_TURN - 1) % CAM_TURN + 1 : (d->cam - marks[i] + CAM_TURN - 1) % CAM_TURN + 1;
		if (d->camAt + ahead < best) best = d->camAt + ahead;
	}
	return best;
}
static void camTo(struct Lane* d, int64_t t) {
	int const way = camWay(d);
	if (way && t > d->camAt) {
		int64_t const turned = t - d->camAt;
		int64_t const to = d->cam + way * turned;
		bool const lifts = way > 0 && (turned >= CAM_TURN || to >= (d->cam < CAM_LIFT ? CAM_LIFT : CAM_LIFT + CAM_TURN));
		d->cam = (int32_t) (((to % CAM_TURN) + CAM_TURN) % CAM_TURN);
		if (lifts && d->ball == LANE_INSIDE) d->ball = LANE_BACK, d->ballAt = t + BACK;
	}
	d->camAt = t;
}

static uint8_t laneIn(enum H8Port port) {
	return port == H8_P7 ? now->port7 : port == H8_PA ? now->portA : port == H8_PB ? now->portB : 0xFF;
}
static void laneOut(enum H8Port port, uint8_t v) {
	if (port != H8_PB) return;
	camTo(now, now->chip.clock);
	now->motor = v;
}
static uint8_t laneRead(uint32_t at) {
	(void) at;
	return 0xFF;
}
static void laneWrite(uint32_t at, uint8_t v) {
	(void) at, (void) v;
}
static void txTo(struct Lane* d, int64_t t) {  // the bits whose middles have gone by
	while (d->txStart && d->txStart + (int64_t) d->txBit * LANE_BIT + LANE_BIT / 2 <= t) {
		if (d->txBit <= 8) {
			if (d->txBit) d->txByte = (uint8_t) (d->txByte >> 1 | (d->tx ? 0x80 : 0));
			d->txBit++;
			continue;
		}
		if (d->tx && d->outCount < LANE_QUEUE) d->out[(d->outHead + d->outCount++) % LANE_QUEUE] = d->txByte;
		if (d->log) fprintf(stderr, "lane> %02x\n", d->txByte);
		d->txStart = 0;
	}
}
static void laneSent(unsigned serial, bool level) {
	struct Lane* const d = now;
	if (serial) return;
	txTo(d, d->chip.clock);
	if (!d->txStart && d->tx && !level) d->txStart = d->chip.clock, d->txBit = 0, d->txByte = 0;
	d->tx = level;
}
static const struct H8Bus bus = { .read = laneRead, .write = laneWrite, .in = laneIn, .out = laneOut, .sent = laneSent };
static struct H8Bus running;  // (the chip keeps a pointer to its bus while it runs)

static const struct H8Bus* busOf(const struct Lane* d) {
	running = bus;
	running.rom = d->rom, running.romMask = d->romSize - 1;
	return &running;
}

void lanePower(struct Lane* d) {
	memset(d, 0, offsetof(struct Lane, rom));
	d->tx = true;
	d->ball = LANE_HAND;
	d->cam = CAM_LIFT;
	d->motor = 0x30;
	now = d;
	h8Power(&d->chip, H8_3002);
	laneShown(d);
}
void laneRun(struct Lane* d, int64_t until) {
	now = d;
	const struct H8Bus* const b = busOf(d);
	while (d->chip.clock < until) {
		int64_t to = until;
		if (d->inCount) {
			int64_t const edge = d->lineAt + (int64_t) d->lineBit * LANE_IN_BIT;
			if (edge <= d->chip.clock) {
				uint8_t const v = d->in[d->inHead];
				h8Line(&d->chip, 0, d->lineBit == 0 ? false : d->lineBit <= 8 ? v >> (d->lineBit - 1) & 1 : true);
				if (++d->lineBit == 10) {
					d->inHead = (uint16_t) ((d->inHead + 1) % LANE_QUEUE), d->inCount--;
					d->lineBit = 0, d->lineAt = edge + LANE_IN_BIT;
				}
				continue;
			}
			if (edge < to) to = edge;
		}
		int64_t const shown = laneShown(d), cam = camNext(d);
		if (shown < to) to = shown;
		if (cam < to) to = cam;
		h8Run(&d->chip, b, to);
		txTo(d, d->chip.clock);
		camTo(d, d->chip.clock);
		if (d->ball == LANE_BACK && d->chip.clock >= d->ballAt) d->ball = LANE_HAND;
	}
	laneShown(d);
}
void laneThrow(struct Lane* d, int32_t aim, int32_t drift, int32_t speed) {
	if (d->ball != LANE_HAND || speed <= 0) return;
	d->ball = LANE_ROLLING, d->throwAt = d->chip.clock;
	d->aim = aim, d->drift = drift, d->speed = speed;
	if (d->log) fprintf(stderr, "lane: thrown at %.1f mm, %d/256 aside, %d mm/s\n", aim / 256.0, drift, speed);
}
void laneSend(struct Lane* d, uint8_t v) {
	if (d->log) fprintf(stderr, "lane< %02x\n", v);
	if (d->inCount >= LANE_QUEUE) return;
	if (!d->inCount) d->lineAt = d->chip.clock, d->lineBit = 0;
	d->in[(d->inHead + d->inCount++) % LANE_QUEUE] = v;
}
uint16_t laneTake(struct Lane* d) {
	if (!d->outCount) return 0;
	uint8_t const v = d->out[d->outHead];
	d->outHead = (uint16_t) ((d->outHead + 1) % LANE_QUEUE), d->outCount--;
	return 0x100 | v;
}
void laneState(struct Lane* d, struct SaveState* s) {
	stateBytes(s, d, offsetof(struct Lane, rom));
	if (!s->load || !s->data) return;
	STATE_BOOLS(&d->tx);
	d->inHead %= LANE_QUEUE, d->outHead %= LANE_QUEUE;
	if (d->inCount > LANE_QUEUE) d->inCount = 0;
	if (d->outCount > LANE_QUEUE) d->outCount = 0;
	if (d->lineBit > 9) d->lineBit = 0;
	if (d->txBit > 9) d->txStart = 0;
	if (d->inCount) d->lineAt = stateClamp(d->lineAt, d->chip.clock - 10 * LANE_IN_BIT, d->chip.clock + 10 * LANE_IN_BIT);  // (else it's next set)
	if (d->txStart) d->txStart = stateClamp(d->txStart, d->chip.clock - 10 * LANE_BIT, d->chip.clock);
	h8Loaded(&d->chip, H8_3002);
	d->ball &= 3;
	d->cam = (int32_t) stateClamp(d->cam, 0, CAM_TURN - 1);
	d->camAt = stateClamp(d->camAt, d->chip.clock - CAM_TURN, d->chip.clock);
	d->speed = (int32_t) stateClamp(d->speed, 1, 20000);
	d->drift = (int32_t) stateClamp(d->drift, -1024, 1024);
	if (d->ball == LANE_BACK) d->ballAt = stateClamp(d->ballAt, d->chip.clock, d->chip.clock + BACK);
}

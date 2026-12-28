/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "jvs.h"

#include "psx.h"

#include <stdio.h>
#include <string.h>

enum { SYNC = 0xE0, MARK = 0xD0, EVERY = 0xFF };
enum { GOOD = 1, UNKNOWN = 2, BAD_SUM = 3, BAD_VALUE = 2 };
enum { TURN = 24 };  // bits between a message's end and its answer

void jvsReset(struct Jvs* j) {
	j->next = 0;
	j->size = j->given = j->got = 0;
	j->bitsIn = j->byteIn = j->bitsOut = 0;
	j->escaped = j->hears = false;
	memset(j->address, 0, sizeof j->address);
	memset(j->coins, 0, sizeof j->coins);
	memset(j->coinIn, 0, sizeof j->coinIn);
}
bool jvsReady(const struct Jvs* j) {
	return j->address[0] != 0;
}
void jvsCoin(struct Jvs* j, int slot, bool in) {
	if (in && !j->coinIn[slot]) j->coins[slot] = (uint16_t) ((j->coins[slot] + 1) & 0x3FFF);
	j->coinIn[slot] = in;
}

// One command for a board: what it adds to the answer at *to, and how many bytes of the message it took. 0: one of its
// values is wrong; -1: the board doesn't know it
static int command(struct Jvs* j, int unit, const uint8_t* m, int n, uint8_t** to) {
	uint8_t* o = *to;
	int took = 1;
	int const one = n > 1 ? m[1] : -1;
	switch (m[0]) {
	case 0x10: {
		size_t const size = strlen(j->names[unit]) + 1;
		*o++ = GOOD;
		memcpy(o, j->names[unit], size);
		o += size;
		break;
	}
	case 0x11: *o++ = GOOD, *o++ = 0x11; break;  // the revisions: of the commands, of JVS, of the line
	case 0x12: *o++ = GOOD, *o++ = 0x20; break;
	case 0x13: *o++ = GOOD, *o++ = 0x10; break;
	case 0x14: {  // what it has: two players with 16 switches, two coin slots, 8 analog inputs of 16 bits, 8 outputs
		static const uint8_t has[] = { 1, 2, 16, 0, 2, 2, 0, 0, 3, 8, 16, 0, 0x12, 8, 0, 0, 0 };
		*o++ = GOOD;
		if (unit) *o++ = 0;
		else memcpy(o, has, sizeof has), o += sizeof has;
		break;
	}
	case 0x15:  // the main board's name
		while (took < n && m[took]) took++;
		took++;
		*o++ = GOOD;
		break;
	case 0x20:
		if (n < 3 || one > 2 || m[2] > 2) return 0;
		*o++ = GOOD, *o++ = j->system;
		for (int p = 0; p < one; p++) for (int b = 0; b < m[2]; b++) *o++ = (uint8_t) (j->players[p] >> 8 * b);
		took = 3;
		break;
	case 0x21:
		if (one < 0 || one > 2) return 0;
		*o++ = GOOD;
		for (int i = 0; i < one; i++) *o++ = (uint8_t) (j->coins[i] >> 8), *o++ = (uint8_t) j->coins[i];
		took = 2;
		break;
	case 0x22:
		if (one < 0 || one > 8) return 0;
		*o++ = GOOD;
		for (int i = 0; i < one; i++) *o++ = (uint8_t) (j->analog[i] >> 8), *o++ = (uint8_t) j->analog[i];
		took = 2;
		break;
	case 0x30: case 0x35:  // coins taken off, or put on
		if (n < 4 || one < 1 || one > 2) return 0;
		j->coins[one - 1] = (uint16_t) ((j->coins[one - 1] + (m[0] == 0x35 ? 1 : -1) * (m[2] << 8 | m[3])) & 0x3FFF);
		*o++ = GOOD;
		took = 4;
		break;
	case 0x32: case 0x33:  // the lamps, and the like: so many bytes, or so many words
		took = 2 + one * (m[0] == 0x33 ? 2 : 1);
		if (one < 0 || took > n) return 0;
		*o++ = GOOD;
		break;
	case 0x37: case 0x38:
		if (n < 3) return 0;
		*o++ = GOOD;
		took = 3;
		break;
	case 0x70: {  // Namco's own: 1 reads 8 bytes it keeps for the game, 2 is its program's date, 3 not known, 4 the program's sum
		static const uint8_t date[8] = { 0x19, 0x98, 0x04, 0x09, 0x04, 0x15, 0x11, 0x14 };
		*o++ = GOOD;
		took = one == 1 ? 4 : one == 0x18 ? 6 : 2;
		if (one == 1) memset(o, 0xFF, 8), o += 8;
		else if (one == 2) memcpy(o, date, 8), o += 8;
		else if (one == 4) *o++ = 0, *o++ = 0;
		break;
	}
	case 0x71:  // (what it keeps: 1 and its 8 bytes. The longer ones, such as the lamps' patterns, end their message)
		*o++ = GOOD;
		took = one == 1 ? 10 : n;
		break;
	case 0x72:  // the printer: it's always there, with paper, and done
		if (!unit) return -1;
		*o++ = GOOD;
		took = 2;
		if (one == 3) *o++ = 1;
		else if (one == 5) took = 3;
		else if (one == 7) took = n > 2 ? 3 + m[2] : 3;
		break;
	default:
		if (j->log) fprintf(stderr, "jvs: board %d is asked %02x %02x, %d bytes\n", unit, m[0], one & 0xFF, n);
		return -1;
	}
	*to = o;
	return took > n ? 0 : took;
}

static void message(struct Jvs* j, int64_t now) {
	const uint8_t* const m = j->message;  // to, how many follow, the commands, and the sum of all before it
	int const n = j->got - 3;
	uint8_t body[2 * JVS_LONGEST], *o = body;
	uint8_t sum = 0;
	for (int i = 0; i < j->got - 1; i++) sum = (uint8_t) (sum + m[i]);
	if (m[0] == EVERY && n >= 1 && m[2] == 0xF0) {  // the reset
		memset(j->address, 0, sizeof j->address);
		return;
	}
	int unit = -1;
	bool const names = m[0] == EVERY && n >= 2 && m[2] == 0xF1;
	for (int i = 0; i < JVS_UNITS; i++) {  // (an address goes to the farthest board without one)
		if (j->names[i] && (names ? !j->address[i] : m[0] == EVERY || (m[0] && j->address[i] == m[0]))) unit = i;
	}
	if (unit < 0) return;
	if (sum != m[j->got - 1]) {
		*o++ = BAD_SUM;
	} else if (names) {
		j->address[unit] = m[3];
		*o++ = GOOD, *o++ = GOOD;
	} else {
		*o++ = GOOD;
		for (int at = 0; at < n && o < body + JVS_LONGEST - 80;) {
			int const took = command(j, unit, m + 2 + at, n - at, &o);
			if (took < 0) *body = UNKNOWN;
			else if (!took) *o++ = BAD_VALUE;
			if (took <= 0) break;
			at += took;
		}
	}
	int const size = (int) (o - body);
	uint8_t head[2] = { 0, (uint8_t) (size + 1) };
	sum = 0;
	j->size = 0;
	j->answer[j->size++] = SYNC;
	for (int i = 0; i < size + 3; i++) {
		uint8_t const v = i < 2 ? head[i] : i < size + 2 ? body[i - 2] : sum;
		sum = (uint8_t) (sum + v);
		if (v == SYNC || v == MARK) j->answer[j->size++] = MARK, j->answer[j->size++] = (uint8_t) (v - 1);
		else j->answer[j->size++] = v;
	}
	if (j->log) {
		fprintf(stderr, "jvs: %02x:", m[0]);
		for (int i = 0; i < n; i++) fprintf(stderr, " %02x", m[2 + i]);
		fprintf(stderr, " ->");
		for (int i = 0; i < size && i < 24; i++) fprintf(stderr, " %02x", body[i]);
		fprintf(stderr, "\n");
	}
	j->given = 0, j->bitsOut = 0;
	j->next = now + TURN * j->bit;
}

static void byteIn(struct Jvs* j, int64_t now, uint8_t v) {
	if (v == SYNC) {
		j->got = 0;
		j->hears = true, j->escaped = false;
		return;
	}
	if (!j->hears) return;
	if (v == MARK && !j->escaped) {
		j->escaped = true;
		return;
	}
	if (j->escaped) v++;
	j->escaped = false;
	j->message[j->got++] = v;
	if (j->got == 2 && !v) j->hears = false;
	if (j->got < 2 || j->got < j->message[1] + 2) {
		if (j->got == JVS_LONGEST) j->hears = false;
		return;
	}
	j->hears = false;
	message(j, now);
}
void jvsSent(struct Jvs* j, int64_t now, bool level) {  // (called once a bit: a start of 0, eight from the lowest, a stop of 1)
	if (!j->bitsIn) {
		if (!level) j->bitsIn = 1;
		return;
	}
	if (j->bitsIn <= 8) {
		j->byteIn = (uint8_t) (j->byteIn >> 1 | (level ? 0x80 : 0));
		j->bitsIn++;
		return;
	}
	j->bitsIn = 0;
	if (level) byteIn(j, now, j->byteIn);
}
void jvsByte(struct Jvs* j, uint8_t v) {
	byteIn(j, 0, v);
}
uint16_t jvsTake(struct Jvs* j) {
	if (j->given >= j->size) return 0;
	uint8_t const v = j->answer[j->given++];
	if (j->given >= j->size) j->next = 0;
	return 0x100 | v;
}
bool jvsBit(struct Jvs* j) {
	unsigned const i = j->bitsOut++;
	bool const level = i == 0 ? false : i <= 8 ? j->answer[j->given] >> (i - 1) & 1 : true;
	j->next += j->bit;
	if (i == 9) {
		j->bitsOut = 0;
		if (++j->given >= j->size) j->next = 0;
	}
	return level;
}

void jvsState(struct Jvs* j, struct SaveState* s) {
	STATE(s, j->next);
	STATE(s, j->size);
	STATE(s, j->given);
	STATE(s, j->got);
	STATE(s, j->bitsIn);
	STATE(s, j->byteIn);
	STATE(s, j->bitsOut);
	STATE(s, j->escaped);
	STATE(s, j->hears);
	STATE(s, j->address);
	STATE(s, j->coins);
	STATE(s, j->coinIn);
	STATE(s, j->message);
	STATE(s, j->answer);
}
void jvsLoaded(struct Jvs* j, int64_t now) {
	STATE_BOOLS(&j->escaped, &j->hears, &j->coinIn[0], &j->coinIn[1]);
	if (j->bitsIn > 9) j->bitsIn = 0;
	if (j->bitsOut > 9) j->bitsOut = 0;
	if (j->got >= JVS_LONGEST) j->got = 0, j->hears = false;
	if (j->size > sizeof j->answer || j->given >= j->size) j->next = 0;
	if (j->next) j->next = stateClamp(j->next, now - 4096, now + TURN * j->bit);
}

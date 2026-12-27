/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/flash.h"

#include "psx.h"

#include <string.h>

// How the chips answer is as MAME's machine/intelfsh.cpp notes it.

enum { SECOND = 33868800 };
enum Mode { READS, STATUS, IDENTIFIES, PROGRAMS, ERASES };

void flashReset(struct Flash* c) {
	c->mode = READS;
	c->readyAt = 0;
}

uint16_t flashRead(const struct Flash* c, int64_t now, uint32_t a) {
	switch (c->mode) {
	case IDENTIFIES: {
		uint32_t const word = a >> 1 & 0xFF;
		return word == 0 ? c->maker : word == 1 ? c->device : 0;
	}
	case STATUS: case PROGRAMS: case ERASES: return now >= c->readyAt ? 0x80 : 0;
	}
	a &= c->size - 1;
	return (uint16_t) (c->data[a] | c->data[a + 1] << 8);
}

static void erase(struct Flash* c, uint32_t a, int64_t now, bool exact) {
	a &= c->size - 1;
	uint32_t first = a & ~0xFFFFu, size = 0x10000;
	int64_t time = SECOND;
	if (c->large) first = a & ~0x1FFFFu, size = 0x20000;
	if (c->boot) {
		if (a < 0x4000) first = 0, size = 0x4000;
		else if (a < 0x8000) first = a & 0x6000, size = 0x2000;
		else if (a < 0x20000) first = 0x8000, size = 0x18000;
		else first = a & ~0x1FFFFu, size = 0x20000;
		time = SECOND * 3 / (a < 0x8000 ? 10 : 5);
	}
	memset(c->data + first, 0xFF, size);
	c->readyAt = now + (exact ? time : time / 50);
	c->mode = STATUS;
}

bool flashWrites(const struct Flash* c) {
	return c->mode == PROGRAMS || c->mode == ERASES;
}

bool flashWrite(struct Flash* c, int64_t now, uint32_t a, uint16_t v, bool exact) {
	if (now < c->readyAt) return false;
	uint8_t const mode = c->mode;
	if (mode == PROGRAMS) {
		a &= c->size - 1;
		c->data[a] &= (uint8_t) v, c->data[a + 1] &= (uint8_t) (v >> 8);
		c->mode = STATUS;
		return true;
	}
	if (mode == ERASES && (v & 0xFF) == 0xD0) {
		erase(c, a, now, exact);
		return true;
	}
	switch (v & 0xFF) {
	case 0xFF: c->mode = READS; break;
	case 0x90: c->mode = IDENTIFIES; break;
	case 0x70: case 0x50: c->mode = STATUS; break;
	case 0x40: case 0x10: c->mode = PROGRAMS; break;
	case 0x20: c->mode = ERASES; break;
	default: if (mode == ERASES) c->mode = STATUS;
	}
	return false;
}

void flashLoaded(struct Flash* c, int64_t now) {
	if (c->mode > ERASES) c->mode = READS;
	c->readyAt = stateClamp(c->readyAt, 0, now + SECOND);
}

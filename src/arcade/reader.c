/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "reader.h"

#include "psx.h"

#include <stdlib.h>
#include <string.h>

// What it answers follows MAME's description of it (k573mcr.cpp, by its authors' work on the real one)
enum { RAM = 0x400000, BLOCK = 128, BLOCKS = 1024, SYNC = 0xE0, NO_ADDRESS = 0xFF, GOOD = 1, UNKNOWN = 2 };
enum { CARD_ERROR = 0x0002, CARD_NONE = 0x0008, CARD_THERE = 0x8000 };

struct Reader {
	uint8_t* ram;
	struct Memcard* cards;
	uint8_t address;
	bool written;         // the first write a game asks for only starts the card
	uint16_t status;
	uint8_t in[260];      // the packet coming: its mark, address, size, commands and sum
	uint16_t inAt;
	uint8_t out[600];
	uint16_t outAt, outSize;
};

struct Reader* readerCreate(struct Memcard* cards) {
	struct Reader* r = calloc(1, sizeof *r);
	if (r && !(r->ram = calloc(1, RAM))) {
		free(r);
		return NULL;
	}
	if (r) {
		r->cards = cards;
		readerReset(r);
	}
	return r;
}

void readerFree(struct Reader* r) {
	if (r) free(r->ram);
	free(r);
}

void readerReset(struct Reader* r) {
	memset(r->ram, 0, RAM);
	r->address = NO_ADDRESS;
	r->written = false;
	r->status = 0;
	r->inAt = r->outAt = r->outSize = 0;
}

static uint32_t get(const uint8_t* b, int n) {
	uint32_t v = 0;
	while (n--) v = v << 8 | *b++;
	return v;
}

// Copies blocks between a card and the RAM
static void cardCopy(struct Reader* r, uint32_t card, uint32_t at, uint32_t count, bool write) {
	struct Memcard* c = &r->cards[card >> 15 & 1];
	uint32_t const from = card & 0x7FFF;
	r->status = CARD_NONE;
	if (!c->present) return;
	r->status = CARD_THERE;
	if (write && !r->written) return;
	if (from + count > BLOCKS || at > RAM || count * BLOCK > RAM - at) {
		r->status = CARD_ERROR;
		return;
	}
	if (write) {
		memcpy(c->data + from * BLOCK, r->ram + at, count * BLOCK);
		c->dirty = true;
	} else {
		memcpy(r->ram + at, c->data + from * BLOCK, count * BLOCK);
	}
}

// Runs one command of a packet and adds its reply. Gives the command's length, 0 when it isn't known.
static uint32_t command(struct Reader* r, const uint8_t* c, uint32_t size, uint8_t** reply) {
	static const char name[] = "KONAMI CO.,LTD.;White I/O;Ver1.0;White I/O PCB";
	uint8_t* o = *reply;
	uint32_t n = 0;
#define NEED(k) do { if (size < (k)) return 0; n = (k); } while (0)
	*o++ = GOOD;
	switch (c[0]) {
	case 0x10:
		memcpy(o, name, sizeof name);
		o += sizeof name;
		n = 1;
		break;
	case 0x11: *o++ = 0x11; n = 1; break;  // the versions of the commands, of JVS and of how it's talked to
	case 0x12: *o++ = 0x20; n = 1; break;
	case 0x13: *o++ = 0x10; n = 1; break;
	case 0x14: *o++ = 0; n = 1; break;     // what it has of JVS's usual controls: none
	case 0x70: {  // its RAM: 0 reads, 1 writes, 2 runs a program put there
		NEED(5);
		uint32_t const at = get(c + 2, 3);
		if (c[1] == 2) break;
		NEED(6);
		if (at > RAM || c[5] > RAM - at) return 0;
		if (c[1] == 0) {
			memcpy(o, r->ram + at, c[5]);
			o += c[5];
		} else if (c[1] == 1) {
			uint32_t const count = c[5];
			NEED(6 + count);
			memcpy(r->ram + at, c + 6, count);
		} else {
			return 0;
		}
		break;
	}
	case 0x71:
		*o++ = r->status >> 8;
		*o++ = r->status & 0xFF;
		n = 1;
		break;
	case 0x72: {  // the security plates, by the lowest bit
		NEED(2);
		uint32_t at;
		switch (c[1] & ~1) {
		case 0x00: break;
		case 0x10: NEED(10); break;
		case 0x20:  // which one it is: two letters and their sum
			NEED(9);
			at = get(c + 4, 3);
			if (at > RAM - 5) return 0;
			memcpy(r->ram + at, (const uint8_t[4]) { 'J', c[1] & 1 ? 'A' : 'B' }, 4);
			r->ram[at + 4] = (uint8_t) ~(r->ram[at] + r->ram[at + 1]);
			break;
		case 0x40:
			NEED(5);
			at = get(c + 2, 3);
			if (at > RAM - 5) return 0;
			memcpy(r->ram + at, (const uint8_t[5]) { 0xFF, 0xFF, 0xAC, 0x09, 0x00 }, 5);
			break;
		default: return 0;
		}
		break;
	}
	case 0x73: n = 1; break;
	case 0x76:  // a card: 74 reads it into RAM, 75 writes it
		NEED(9);
		if (c[1] == 0x74) cardCopy(r, get(c + 2, 2), get(c + 4, 3), get(c + 7, 2), false);
		else if (c[1] == 0x75) cardCopy(r, get(c + 5, 2), get(c + 2, 3), get(c + 7, 2), true), r->written = true;
		else return 0;
		*o++ = GOOD;
		break;
	case 0x77:  // controllers in its slots: none
		memset(o, 0, 4);
		o += 4;
		n = 1;
		break;
	default: return 0;
	}
#undef NEED
	*reply = o;
	return n;
}

static void packet(struct Reader* r, uint8_t to, const uint8_t* c, uint32_t size) {
	r->outAt = r->outSize = 0;
	uint8_t* o = r->out + 3;
	*o++ = GOOD;
	if (size >= 2 && c[0] == 0xF0 && c[1] == 0xD9) {  // a reset, which has no reply
		readerReset(r);
		return;
	}
	if (size == 2 && c[0] == 0xF1) {
		r->address = c[1];
		*o++ = GOOD;
	} else {
		if ((to != 0xFF && to != r->address) || r->address == NO_ADDRESS) return;
		while (size) {
			// (no reply of a command is over 256 bytes)
			uint32_t const n = o - r->out > 256 ? 0 : command(r, c, size, &o);
			if (!n) {
				r->out[3] = UNKNOWN;
				o = r->out + 4;
				break;
			}
			c += n;
			size -= n;
		}
	}
	// (the games take a packet as it's meant, without the marks JVS puts before the bytes E0 and D0)
	r->out[0] = SYNC;
	r->out[1] = 0;
	r->out[2] = (uint8_t) (o - r->out - 2);
	uint8_t sum = 0;
	for (const uint8_t* b = r->out + 1; b < o; b++) sum += *b;
	*o++ = sum;
	*o = 0;
	r->outSize = (uint16_t) (o - r->out);
}

void readerWrite(struct Reader* r, uint16_t v) {
	r->in[r->inAt++] = (uint8_t) v;
	r->in[r->inAt++] = (uint8_t) (v >> 8);
	if (r->in[0] != SYNC) r->inAt = 0;
	uint32_t const size = r->inAt > 2 ? r->in[2] + 3u : 0;
	if (size < 5 || r->inAt < size) {
		if (r->inAt + 2u > sizeof r->in) r->inAt = 0;
		return;
	}
	r->inAt = 0;
	uint8_t sum = 0;
	for (uint32_t i = 1; i < size - 1; i++) sum += r->in[i];
	if (r->in[1] && sum == r->in[size - 1]) packet(r, r->in[1], r->in + 3, size - 4);
}

uint16_t readerRead(struct Reader* r) {
	if (r->outAt >= r->outSize) return 0;
	uint16_t const v = (uint16_t) (r->out[r->outAt] | r->out[r->outAt + 1] << 8);
	r->outAt += 2;
	return v;
}

bool readerReady(const struct Reader* r) {
	return r->outAt < r->outSize;
}

bool readerAddressed(const struct Reader* r) {
	return r->address != NO_ADDRESS;
}

void readerState(struct Reader* r, struct SaveState* s) {
	stateBytes(s, r->ram, RAM);
	STATE(s, r->address);
	STATE(s, r->written);
	STATE(s, r->status);
	STATE(s, r->in);
	STATE(s, r->inAt);
	STATE(s, r->out);
	STATE(s, r->outAt);
	STATE(s, r->outSize);
	if (!s->load || !s->data) return;
	STATE_BOOLS(&r->written);
	if (r->inAt + 2u > sizeof r->in) r->inAt = 0;
	if (r->outSize + 2u > sizeof r->out) r->outSize = 0;
}

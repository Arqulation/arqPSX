/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/x76.h"

#include <string.h>

// What the chip does was read from MAME's notes on it.

enum { IDLE, ANSWER, COMMAND, ADDRESS, PASSWORD, POLL, READ, READ_CONFIG, WRITE, WRITE_CONFIG, WRITE_PASSWORD };
enum { OP_WRITE = 0x00, OP_READ = 0x20, OP_WRITE_CONFIG = 0x40, OP_READ_CONFIG = 0x60, OP_SETUP = 0x80 };
// OP_SETUP's address says what it does
enum { SET_WRITE = 0x00, SET_READ = 0x10, SET_CONFIG = 0x20, CLEAR_WRITE = 0x30, CLEAR_READ = 0x40, SET_REGISTERS = 0x50, GET_REGISTERS = 0x60, FILL_0 = 0x70, FILL_1 = 0x80 };
// config[2]'s bits, over the count of wrong passwords in config[4] and its limit in config[3]
enum { COUNT_WRONG = 4, FORGIVE = 8 };

void x76Load(struct X76* c, const uint8_t* dump, size_t size) {
	memset(c, 0, sizeof *c);
	c->answer[0] = 0x19;
	c->answer[1] = 0x55;
	c->answer[2] = 0xAA;
	c->answer[3] = 0x55;
	if (size == X76F041_SIZE) {
		memcpy(c->answer, dump, 4);
		memcpy(c->passWrite, dump + 4, 8);
		memcpy(c->passRead, dump + 12, 8);
		memcpy(c->passConfig, dump + 20, 8);
		memcpy(c->config, dump + 28, 8);
		memcpy(c->data, dump + 36, 512);
	}
	if (size == X76F100_SIZE) {
		c->small = true;
		memcpy(c->answer, dump, 4);
		memcpy(c->passWrite, dump + 4, 8);
		memcpy(c->passRead, dump + 12, 8);
		memcpy(c->data, dump + 20, 112);
	}
	x76Reset(c);
}

void x76Reset(struct X76* c) {
	c->cs = c->rst = c->scl = c->sda = c->out = false;
	c->phase = IDLE;
	c->bit = 0;
	c->count = 0;
}

// A state loaded: no phase fills the buffer past its end. (A read's count goes on, its place is taken round)
void x76Loaded(struct X76* c) {
	if (c->phase == PASSWORD || c->phase == WRITE) c->count &= 7;
	if (c->phase == WRITE_PASSWORD) c->count &= 15;
	c->bit = c->bit > 8 ? 0 : c->bit;
}

static void enter(struct X76* c, int phase) {
	c->phase = (uint8_t) phase;
	c->count = 0;
}

static void refuse(struct X76* c) {
	enter(c, IDLE);
	c->out = true;
}

// The password the command asks for
static uint8_t* password(struct X76* c) {
	if (c->small) return (c->command & 0xE1) == 0x81 ? c->passRead : c->passWrite;
	int const op = c->command & 0xE0;
	if (op == OP_WRITE || (op == OP_SETUP && c->address == SET_WRITE)) return c->passWrite;
	if (op == OP_READ || (op == OP_SETUP && c->address == SET_READ)) return c->passRead;
	return c->passConfig;
}

static void allow(struct X76* c) {
	if (c->small) {
		c->wrong = 0;
		enter(c, !(c->command & 0x80) ? IDLE : c->command & 1 ? READ : WRITE);
		return;
	}
	if (c->config[2] & FORGIVE) c->config[4] = 0;
	switch (c->command & 0xE0) {
	case OP_READ: case OP_READ_CONFIG: enter(c, READ); return;
	case OP_WRITE: case OP_WRITE_CONFIG: enter(c, WRITE); return;
	case OP_SETUP: break;
	default: enter(c, IDLE); return;
	}
	enter(c, IDLE);
	switch (c->address) {
	case SET_WRITE: case SET_READ: case SET_CONFIG: enter(c, WRITE_PASSWORD); break;
	case CLEAR_WRITE: memset(c->passWrite, 0, 8); break;
	case CLEAR_READ: memset(c->passRead, 0, 8); break;
	case SET_REGISTERS: enter(c, WRITE_CONFIG); break;
	case GET_REGISTERS: enter(c, READ_CONFIG); break;
	case FILL_0: case FILL_1: {
		int const v = c->address == FILL_1 ? 0xFF : 0;
		memset(c->data, v, sizeof c->data);
		memset(c->passWrite, v, 8);
		memset(c->passRead, v, 8);
		memset(c->passConfig, v, 8);
		memset(c->config, v, 8);
		break;
	}
	}
}

// The access bits of the 128 bytes addressed: 8 a write needs its password, 4 a read does, 2 no writes,
// 1 bits may only be set (with 2: no reads either)
static int access(const struct X76* c) {
	return c->config[c->command & 1] >> (c->address & 0x80 ? 4 : 0) & 15;
}

static void addressed(struct X76* c) {
	int const op = c->command & 0xE0;
	bool const spent = (c->config[2] & COUNT_WRONG) && c->config[3] == c->config[4];
	bool const setup = op == OP_SETUP;
	if (spent && ((c->config[2] & 0xC0) == 0x80 || !setup)) {
		refuse(c);
		return;
	}
	if (setup) {
		if (c->address == CLEAR_WRITE || c->address == CLEAR_READ || c->address == FILL_0 || c->address == FILL_1) allow(c);
		else enter(c, PASSWORD);
		return;
	}
	int const bits = access(c);
	if ((op == OP_READ && (bits & 3) == 3) || (op == OP_WRITE && (bits & 2))) refuse(c);
	else if ((op == OP_READ && !(bits & 4)) || (op == OP_WRITE && !(bits & 8))) allow(c);
	else enter(c, PASSWORD);
}

// The byte of the data the count is at: it goes round within its 128. (Past the X76F100's end, bytes that
// aren't otherwise used)
static uint8_t* cell(struct X76* c, unsigned n) {
	if (c->small) {
		unsigned const at = (c->command >> 1 & 15) * 8u + n;
		if (at < 112) return &c->data[at];
		c->data[511] = 0;
		return &c->data[511];
	}
	unsigned const at = (c->command & 1u) << 8 | c->address;
	return &c->data[(at & 0x180) | ((at + n) & 0x7F)];
}

// A whole byte has come
static void received(struct X76* c, uint8_t v) {
	c->out = false;  // (acknowledged)
	switch (c->phase) {
	case COMMAND:
		c->command = v;
		enter(c, c->small ? PASSWORD : ADDRESS);
		break;
	case ADDRESS:
		c->address = v;
		addressed(c);
		break;
	case PASSWORD:
		c->buffer[c->count++] = v;
		if (c->count == 8) {
			c->right = !memcmp(c->buffer, password(c), 8);
			if (!c->right && c->small) {
				if (++c->wrong == 8) {  // (it wipes itself)
					memset(c->passWrite, 0, 8);
					memset(c->passRead, 0, 8);
					memset(c->data, 0, sizeof c->data);
					c->wrong = 0;
				}
			} else if (!c->right && (c->config[2] & COUNT_WRONG)) {
				c->config[4]++;
			}
			enter(c, POLL);
		}
		break;
	case POLL:  // C0, or 55, asks whether the password was right
		if (v == (c->small ? 0x55 : 0xC0)) {
			if (c->right) allow(c);
			else c->out = true;
		}
		break;
	case WRITE:
		c->buffer[c->count++] = v;
		if (c->count == 8) {
			c->count = 0;
			if (c->small && (c->command == 0xFC || c->command == 0xFE)) {
				memcpy(c->command == 0xFC ? c->passWrite : c->passRead, c->buffer, 8);
				break;
			}
			if (!c->small && (c->command & 0xE0) == OP_WRITE && (access(c) & 3) == 1) {
				for (unsigned i = 0; i < 8; i++) if (c->buffer[i] < *cell(c, i)) c->out = true;
				if (c->out) break;
			}
			for (unsigned i = 0; i < 8; i++) *cell(c, i) = c->buffer[i];
		}
		break;
	case WRITE_CONFIG:
		c->config[c->count++ & 7] = v;
		break;
	case WRITE_PASSWORD:  // (given twice)
		c->buffer[c->count++] = v;
		if (c->count == 16) {
			c->count = 0;
			if (memcmp(c->buffer, c->buffer + 8, 8)) c->out = true;
			else memcpy(password(c), c->buffer, 8);
		}
		break;
	}
}

static void clockRises(struct X76* c) {
	if (c->phase == IDLE || c->phase == ANSWER) return;
	bool const reading = c->phase == READ || c->phase == READ_CONFIG;
	if (c->bit < 8) {
		if (reading) {
			if (c->bit == 0) c->shift = c->phase == READ ? *cell(c, c->count) : c->config[c->count & 7];
			c->out = c->shift >> 7;
			c->shift = (uint8_t) (c->shift << 1);
		} else {
			c->shift = (uint8_t) (c->shift << 1 | c->sda);
		}
		c->bit++;
		return;
	}
	c->bit = 0;
	if (reading) {
		c->out = false;
		if (!c->sda) c->count++;
	} else {
		received(c, c->shift);
	}
}

void x76Write(struct X76* c, bool sda, bool scl, bool cs, bool rst) {
	// The data line moving while the clock is high: down starts a command, up ends it
	if (sda != c->sda && !c->cs && c->scl) {
		c->out = false;
		if (sda) {
			c->phase = IDLE;
		} else {
			if (c->phase == IDLE) c->phase = COMMAND;
			else if (c->phase == READ && !c->small) c->phase = ADDRESS;
			c->bit = 0;
			c->count = 0;
		}
	}
	c->sda = sda;
	if (!c->cs && scl != c->scl) {
		if (scl) {
			clockRises(c);
		} else if (c->phase == ANSWER) {  // (this one from the lowest bit)
			c->out = c->answer[c->count & 3] >> c->bit & 1;
			if (++c->bit == 8) {
				c->bit = 0;
				c->count++;
			}
		}
	}
	c->scl = scl;
	if (cs != c->cs) {
		c->phase = IDLE;
		if (cs) c->out = false;
	}
	c->cs = cs;
	if (rst && !c->rst && !c->cs) {
		enter(c, ANSWER);
		c->bit = 0;
	}
	c->rst = rst;
}

bool x76Read(const struct X76* c) {
	return c->cs || c->out;
}

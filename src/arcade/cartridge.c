/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/cartridge.h"

#include <string.h>

#include "psx.h"

// What the chips do was read from MAME's notes on them.

// --- the ZS01

enum { IDLE, ANSWER, MESSAGE, REPLY };
enum { DO_READ = 1, DO_SCRAMBLED = 4 };
enum { AT_ID = 0xFC, AT_WIPE = 0xFD, AT_CONFIG = 0xFE, AT_KEY = 0xFF };

static uint8_t turnLeft(uint8_t v, int n) {
	return (uint8_t) (v << n | v >> (8 - n));
}

// Each byte is mixed with the scrambled one before it and then goes through the key's 8: an amount to add in
// the low 5 bits, a turn in the high 3
static uint8_t scramble(uint8_t v, const uint8_t* key, uint8_t before) {
	v = (uint8_t) ((v ^ before) + key[0]);
	for (int i = 1; i < 8; i++) v = (uint8_t) (turnLeft(v, key[i] >> 5) + (key[i] & 31));
	return v;
}
static uint8_t unscramble(uint8_t v, const uint8_t* key, uint8_t before) {
	for (int i = 7; i > 0; i--) v = turnLeft((uint8_t) (v - (key[i] & 31)), (8 - (key[i] >> 5)) & 7);
	return (uint8_t) ((v - key[0]) ^ before);
}

static unsigned crc(const uint8_t* p, int n) {
	unsigned v = 0xFFFF;
	while (n--) {
		v ^= (unsigned) *p++ << 8;
		for (int i = 0; i < 8; i++) v = v & 0x8000 ? (v << 1 ^ 0x1021) & 0xFFFF : v << 1;
	}
	return ~v & 0xFFFF;
}

static void wipe(struct Zs01* z) {
	memset(z->data, 0, sizeof z->data);
	memset(z->keyData, 0, 8);
}

// A whole message: what to do, where, 8 bytes and a checksum. The last byte is the first one scrambled.
static void message(struct Zs01* z, const uint8_t* id) {
	uint8_t* m = z->message;
	uint8_t* r = z->reply;
	uint8_t before = 0xFF;
	for (int i = 11; i >= 0; i--) {
		uint8_t const v = m[i];
		m[i] = unscramble(v, z->keyCommand, before);
		before = v;
	}
	if (m[0] & DO_SCRAMBLED) {  // (the 8 bytes with a second key, from the first)
		before = z->last;
		for (int i = 2; i < 10; i++) {
			uint8_t const v = m[i];
			m[i] = unscramble(v, z->keyData, before);
			before = v;
		}
	}
	uint8_t* const cell = m[1] < 14 ? z->data + m[1] * 8 : NULL;
	if (crc(m, 10) != ((unsigned) m[10] << 8 | m[11])) {
		r[0] = 2;
		if (++z->config[5] >= z->config[4]) wipe(z);
	} else if (m[0] & DO_READ) {
		z->config[5] = 0;
		r[0] = 0;
		if (m[1] == AT_ID || m[1] == AT_WIPE) for (int i = 0; i < 8; i++) r[2 + i] = id[7 - i];
		else if (m[1] == AT_CONFIG) memcpy(r + 2, z->config, 8);
		else if (cell) memcpy(r + 2, cell, 8);
		memcpy(z->keyReply, m + 2, 8);  // (a read brings the key its answers are scrambled with)
	} else {
		z->config[5] = 0;
		memset(r, 0, 12);
		if (m[1] == AT_WIPE) wipe(z);
		else if (m[1] == AT_CONFIG) memcpy(z->config, m + 2, 8);
		else if (m[1] == AT_KEY) memcpy(z->keyData, m + 2, 8);
		else if (cell) memcpy(cell, m + 2, 8);
	}
	z->last = r[1];
	unsigned const sum = crc(r, 10);
	r[10] = (uint8_t) (sum >> 8);
	r[11] = (uint8_t) sum;
	before = 0xFF;
	for (int i = 11; i >= 0; i--) before = r[i] = scramble(r[i], z->keyReply, before);
}

static void zs01Rises(struct Zs01* z, const uint8_t* id) {
	if (z->phase != MESSAGE && z->phase != REPLY) return;
	if (z->bit < 8) {
		if (z->phase == REPLY) {
			if (z->bit == 0) z->shift = z->reply[z->count];
			z->out = z->shift >> 7;
			z->shift = (uint8_t) (z->shift << 1);
		} else {
			z->shift = (uint8_t) (z->shift << 1 | z->sda);
		}
		z->bit++;
		return;
	}
	z->bit = 0;
	z->out = false;
	if (z->phase == MESSAGE) {
		z->message[z->count++] = z->shift;
		if (z->count == 12) {
			message(z, id);
			z->count = 0;
			z->phase = REPLY;
		}
	} else if (!z->sda && ++z->count == 12) {
		z->count = 0;
		z->out = true;
		z->phase = MESSAGE;
	}
}

static void zs01Write(struct Zs01* z, bool sda, bool scl, bool cs, bool rst, const uint8_t* id) {
	if (sda != z->sda && !z->cs && z->scl && !sda) {
		if (z->phase == IDLE) z->phase = MESSAGE;
		z->bit = z->count = 0;
		z->out = false;
	}
	z->sda = sda;
	if (!z->cs && scl != z->scl) {
		if (scl) {
			zs01Rises(z, id);
		} else if (z->phase == ANSWER) {
			z->out = z->answer[z->count] >> (7 - z->bit) & 1;
			if (++z->bit == 8) {
				z->bit = 0;
				if (++z->count == 4) {
					z->count = 0;
					z->out = true;
					z->phase = IDLE;
				}
			}
		}
	}
	z->scl = scl;
	z->cs = cs;
	if (rst && !z->rst && !cs) {
		z->phase = ANSWER;
		z->bit = z->count = 0;
	}
	z->rst = rst;
}

// --- the DS2401: the line held low for 480 us resets it, and it answers that it's there; then the command
// comes and the number goes, a bit to each time the line falls (low for long is a 0)

enum { ID_IDLE, ID_COMMAND, ID_GIVE };
enum { US = CPU_HZ / 1000000, ID_RESET = 480 * US, ID_WAIT = 30 * US, ID_HERE = 120 * US, ID_SAMPLE = 30 * US };

void ds2401Write(struct Ds2401* d, int64_t now, bool line) {
	if (line == d->line) return;
	d->line = line;
	if (!line) {
		d->fell = now;
		if (d->phase == ID_GIVE) {
			d->zero = !(d->id[7 - d->count] >> d->bit & 1);
			if (++d->bit == 8) {
				d->bit = 0;
				if (++d->count == 8) d->phase = ID_IDLE;
			}
		}
		return;
	}
	d->rose = now;
	int64_t const low = now - d->fell;
	if (low >= ID_RESET) {
		d->phase = ID_COMMAND;
		d->bit = d->count = 0;
		d->zero = false;
	} else if (d->phase == ID_COMMAND) {
		d->shift = (uint8_t) (d->shift >> 1 | (low < ID_SAMPLE ? 0x80 : 0));
		if (++d->bit == 8) {
			d->bit = 0;
			d->phase = d->shift == 0x33 || d->shift == 0x0F ? ID_GIVE : ID_IDLE;
		}
	}
}

bool ds2401Read(const struct Ds2401* d, int64_t now) {
	if (!d->line) return false;
	if (d->phase == ID_COMMAND && d->bit == 0 && d->rose - d->fell >= ID_RESET && now >= d->rose + ID_WAIT && now < d->rose + ID_WAIT + ID_HERE) return false;
	return !(d->zero && now < d->fell + ID_SAMPLE);
}

void ds2401Reset(struct Ds2401* d) {
	d->line = true;
	d->zero = false;
	d->phase = ID_IDLE;
	d->fell = d->rose = 0;
}

void ds2401Loaded(struct Ds2401* d, int64_t now) {
	STATE_BOOLS(&d->line, &d->zero);
	d->fell = stateClamp(d->fell, 0, now);
	d->rose = stateClamp(d->rose, 0, now);
	d->bit &= 7;
	if (d->phase != ID_IDLE) d->count &= 7;  // (8 once the number has gone)
}

// --- the cartridge

void cartridgeLoad(struct Cartridge* c, const uint8_t* lock, size_t lockSize, const uint8_t* id, size_t idSize) {
	memset(c, 0, sizeof *c);
	if (lockSize == X76F041_SIZE || lockSize == X76F100_SIZE) {
		c->lock = LOCK_X76;
		x76Load(&c->x76, lock, lockSize);
	} else if (lockSize == ZS01_SIZE) {
		c->lock = LOCK_ZS01;
		memcpy(c->zs01.answer, lock, 4);
		memcpy(c->zs01.keyCommand, lock + 4, 8);
		memcpy(c->zs01.keyData, lock + 12, 8);
		memcpy(c->zs01.config, lock + 20, 8);
		memcpy(c->zs01.data, lock + 28, 112);
	}
	if (idSize == 8) {
		c->hasId = true;
		memcpy(c->id.id, id, 8);
	}
	cartridgeReset(c);
}

void cartridgeReset(struct Cartridge* c) {
	x76Reset(&c->x76);
	struct Zs01* z = &c->zs01;
	z->cs = z->rst = z->scl = z->sda = z->out = false;
	z->phase = IDLE;
	z->bit = z->count = z->last = 0;
	ds2401Reset(&c->id);
}

void cartridgeWrite(struct Cartridge* c, int64_t now, uint8_t lines, bool zs01Data) {
	bool const scl = lines & 2, cs = lines & 4, rst = lines & 8;
	if (c->lock == LOCK_X76) x76Write(&c->x76, lines & 1, scl, cs, rst);
	else if (c->lock == LOCK_ZS01) zs01Write(&c->zs01, zs01Data, scl, cs, rst, c->id.id);
	if (c->hasId) ds2401Write(&c->id, now, !(lines & 0x10));
}

bool cartridgeData(const struct Cartridge* c) {
	if (c->lock == LOCK_X76) return x76Read(&c->x76);
	if (c->lock == LOCK_ZS01) return c->zs01.cs || c->zs01.out;
	return false;
}

bool cartridgeId(const struct Cartridge* c, int64_t now) {
	return c->hasId && ds2401Read(&c->id, now);
}

// Which chips are in it stays as it is
void cartridgeState(struct Cartridge* c, struct SaveState* s, int64_t now) {
	uint8_t const lock = c->lock;
	bool const hasId = c->hasId, small = c->x76.small;
	STATE(s, *c);
	if (!s->load || !s->data) return;
	c->lock = lock;
	c->hasId = hasId;
	struct X76* x = &c->x76;
	x->small = small;
	STATE_BOOLS(&x->cs, &x->rst, &x->scl, &x->sda, &x->out, &x->right);
	x76Loaded(x);
	struct Zs01* z = &c->zs01;
	STATE_BOOLS(&z->cs, &z->rst, &z->scl, &z->sda, &z->out);
	if (z->bit > 8) z->bit = 0;
	if (z->count >= 12) z->count = 0;
	ds2401Loaded(&c->id, now);
}

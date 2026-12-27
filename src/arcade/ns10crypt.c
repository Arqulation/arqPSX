/* Copyright (c) Andreas Naive, smf, windyfairy
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later AND BSD-3-Clause
 * From MAME (src/mame/namco/ns10crypt.cpp), BSD-3-Clause: see arqulators/LICENSES/BSD-3-Clause-MAME.txt. */
#include "arcade/ns10crypt.h"

#include <stddef.h>
#include <string.h>

enum KeyKind { KEY_PLAIN, KEY_FORMULA, KEY_TABLE, KEY_COUNTS };
struct Key {
	const char* machine;
	enum KeyKind kind;
	int chips;
	bool big;
	enum Ns10Io io;
	uint32_t constant;   // (and for KEY_TABLE, from bit 16, the bit its table changes)
	uint16_t (*bits)(uint64_t c, uint64_t p);
	uint64_t (*start)(int iv);
	uint8_t order[16];   // which line each bit comes from, the highest first
	uint64_t c[16], p[16];
};

static unsigned odd(uint64_t v) {
	return (unsigned) __builtin_parityll(v);
}

#include "ns10keys.inc"

// The one board of an earlier kind: its mask goes by a count of the words too
static const struct Key first = { .machine = "ns10_mrdrilr2", .kind = KEY_COUNTS, .chips = 0, .order = { 12, 13, 15, 14, 11, 10, 9, 8, 7, 6, 4, 1, 2, 5, 0, 3 } };

static uint16_t reorder(uint16_t v, const uint8_t order[16]) {
	unsigned out = 0;
	for (int i = 0; i < 16; i++) out = out << 1 | (v >> order[i] & 1);
	return (uint16_t) out;
}

bool ns10Key(struct Ns10Cipher* k, const char* machine, int* chips, bool* big, enum Ns10Io* io) {
	memset(k, 0, sizeof *k);
	if (!strcmp(machine, first.machine)) k->key = &first;
	for (size_t i = 0; i < sizeof keys / sizeof *keys; i++) if (!strcmp(machine, keys[i].machine)) k->key = &keys[i];
	if (!k->key) return false;
	memcpy(k->order, k->key->order, sizeof k->order);
	*chips = k->key->chips, *big = k->key->big, *io = k->key->io;
	for (int byte = 0; byte < 16; byte++) {
		const uint64_t* const masks = byte < 8 ? k->key->c : k->key->p;
		for (unsigned v = 0; v < 256; v++) {
			unsigned out = 0;
			for (int j = 0; j < 16; j++) out |= odd(masks[j] >> (byte & 7) * 8 & v) << j;
			k->from[byte][v] = (uint16_t) out;
		}
	}
	return true;
}

uint16_t ns10Order(const struct Ns10Cipher* k, uint16_t v) {
	return reorder(v, k->order);
}

void ns10Begin(struct Ns10Cipher* k, unsigned start) {
	static const uint8_t firstMask[16] = { 16, 16, 16, 0, 4, 9, 16, 16, 16, 8, 16, 1, 16, 9, 16, 5 };  // (16: not known)
	static const uint8_t box[16] = { 0, 12, 13, 6, 2, 4, 9, 8, 11, 1, 7, 15, 10, 5, 14, 3 };
	struct Ns10Stream* const s = &k->stream;
	start &= 15;
	if (k->key->kind == KEY_PLAIN) return;
	s->active = true;
	s->mask = 0;
	if (k->key->kind == KEY_COUNTS) {
		s->mask = firstMask[start];
		s->at = 0;
		return;
	}
	unsigned const b = box[start];
	s->c = k->key->start ? k->key->start((int) start) : (b >> 3 & 1) << 15 | (b >> 2 & 1) << 12 | (b >> 1 & 1) << 11 | (b & 1) << 8;
	s->p = 0;
}

static uint16_t counted(struct Ns10Stream* s, uint16_t v) {
	static const uint8_t plain[16] = { 9, 13, 15, 7, 14, 8, 6, 10, 11, 12, 3, 5, 0, 1, 4, 2 };
	static const uint8_t fromC[16] = { 6, 11, 3, 1, 13, 5, 15, 10, 2, 9, 8, 4, 0, 12, 7, 14 };
	static const uint8_t fromP[16] = { 9, 7, 5, 2, 14, 4, 13, 8, 0, 15, 10, 1, 3, 6, 12, 11 };
	uint16_t const out = s->mask ^ reorder(v, plain);
#define C(n) (v >> (n) & 1u)
#define N(n) (s->at >> (n) & 1u)
	unsigned const bits = N(4) << 15 ^ (C(2) ^ C(5)) << 14 ^ C(0) << 13 ^ (C(4) | C(5)) << 12 ^ N(0) << 11 ^ C(6) << 10 ^
		(C(4) & N(1)) << 8 ^ N(3) << 6 ^ (C(3) | N(7)) << 5 ^ (C(2) ^ N(3)) << 4 ^ N(2) << 3 ^ (C(7) & N(7)) << 2 ^ N(5) << 1 ^ (C(7) | N(1));
#undef C
#undef N
	s->mask = (uint16_t) (bits ^ reorder(v, fromC) ^ reorder(out, fromP) ^ 0xECBE);
	s->at++;
	return out;
}

uint16_t ns10Word(struct Ns10Cipher* k, uint16_t v) {
	struct Ns10Stream* const s = &k->stream;
	if (k->key->kind == KEY_COUNTS) return counted(s, v);
	uint16_t const out = v ^ s->mask;
	s->c = s->c << 16 | v;
	s->p = s->p << 16 | out;
	unsigned mask = k->key->constant & 0xFFFF;
	for (int i = 0; i < 8; i++) mask ^= k->from[i][s->c >> i * 8 & 0xFF] ^ k->from[8 + i][s->p >> i * 8 & 0xFF];
	if (k->key->kind == KEY_TABLE) {
		if (k->tableSize) {
			if (s->at >= k->tableSize * 8) s->at = 0;
			mask ^= (k->table[s->at / 8] >> (7 - s->at % 8) & 1u) << (k->key->constant >> 16);
			s->at++;
		}
	} else {
		mask ^= k->key->bits(s->c, s->p);
	}
	s->mask = (uint16_t) mask;
	return out;
}

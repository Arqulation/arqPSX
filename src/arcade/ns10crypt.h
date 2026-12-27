/* Copyright (c) Andreas Naive, smf, windyfairy
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later AND BSD-3-Clause
 * From MAME (src/mame/namco/ns10crypt.cpp), BSD-3-Clause: see arqulators/LICENSES/BSD-3-Clause-MAME.txt. */
#ifndef ARC_NS10CRYPT_H
#define ARC_NS10CRYPT_H
#include <stdbool.h>
#include <stdint.h>

enum Ns10Io { NS10_NO_IO, NS10_EXIO, NS10_MGEXIO, NS10_EXFINAL };

// What a System 10 ROM board does to the words of its memories: their lines are in another order, and its logic chip
// descrambles a stream of them once told to, each by those before it.
struct Ns10Stream {
	uint64_t c, p;       // the last four words, before and after
	uint32_t at;         // how many so far (or where in the table)
	uint16_t mask;       // the next one's
	bool active;
};
struct Ns10Cipher {
	struct Ns10Stream stream;
	// Not in the state:
	const struct Key* key;
	const uint8_t* table;
	uint32_t tableSize;
	uint8_t order[16];
	uint16_t from[16][256];  // what each byte of c and p adds to the mask
};

// For a machine by MAME's name; false for one that isn't known. chips: how many flash chips, big if they're of 32 MB
bool ns10Key(struct Ns10Cipher* k, const char* machine, int* chips, bool* big, enum Ns10Io* io);
uint16_t ns10Order(const struct Ns10Cipher* k, uint16_t v);
void ns10Begin(struct Ns10Cipher* k, unsigned start);
uint16_t ns10Word(struct Ns10Cipher* k, uint16_t v);

#endif

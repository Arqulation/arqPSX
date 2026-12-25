/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_X76_H
#define ARC_X76_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Xicor's X76F041 and X76F100, the earlier security cartridges' chips: 512 or 112 bytes behind passwords, on
// a two-wire bus with a chip select and a reset. A byte goes over from its highest bit, then a ninth clock acknowledges it.
enum { X76F041_SIZE = 548, X76F100_SIZE = 132 };
struct X76 {
	bool small;  // an X76F100: no configuration, and its commands hold their address
	uint8_t wrong;  // wrong passwords given it in a row
	// The chip's contents, as its dumps have them: the answer to a reset, the write, read and configuration
	// passwords, the configuration registers and the data
	uint8_t answer[4], passWrite[8], passRead[8], passConfig[8], config[8], data[512];
	bool cs, rst, scl, sda;  // the lines in
	bool out;                // its data line
	uint8_t phase, bit, shift, command, address;
	uint16_t count;          // bytes gone over in this phase
	bool right;              // the password given was right
	uint8_t buffer[16];
};
void x76Load(struct X76* c, const uint8_t* dump, size_t size);
void x76Reset(struct X76* c);
void x76Loaded(struct X76* c);
void x76Write(struct X76* c, bool sda, bool scl, bool cs, bool rst);
bool x76Read(const struct X76* c);

#endif

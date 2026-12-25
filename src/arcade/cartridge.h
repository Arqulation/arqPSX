/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_CARTRIDGE_H
#define ARC_CARTRIDGE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "arcade/x76.h"

// Konami's ZS01, the later cartridges' chip: 112 bytes given and taken in messages of 12 bytes, scrambled
// with keys from its dump.
enum { ZS01_SIZE = 140 };
struct Zs01 {
	uint8_t answer[4], keyCommand[8], keyData[8], config[8], data[112];
	uint8_t keyReply[8];
	bool cs, rst, scl, sda, out;
	uint8_t phase, bit, shift, count, last;
	uint8_t message[12], reply[12];
};

// Dallas's DS2401: a serial number of 8 bytes, over one wire
struct Ds2401 {
	uint8_t id[8];
	bool line;
	int64_t fell, rose;  // when the line last did
	uint8_t phase, bit, shift, count;
	bool zero;           // the bit it's giving is a 0
};

struct SaveState;
void ds2401Loaded(struct Ds2401* d, int64_t now);
void ds2401Reset(struct Ds2401* d);
void ds2401Write(struct Ds2401* d, int64_t now, bool line);
bool ds2401Read(const struct Ds2401* d, int64_t now);

// A System 573 security cartridge. Which chip it has goes by the size of its dump.
enum { LOCK_NONE, LOCK_X76, LOCK_ZS01 };
struct Cartridge {
	uint8_t lock;
	bool hasId;
	struct X76 x76;
	struct Zs01 zs01;
	struct Ds2401 id;
};
void cartridgeLoad(struct Cartridge* c, const uint8_t* lock, size_t lockSize, const uint8_t* id, size_t idSize);
void cartridgeReset(struct Cartridge* c);
void cartridgeState(struct Cartridge* c, struct SaveState* s, int64_t now);
// Its lines from the security register, and the ZS01's data line, which is in the control register
void cartridgeWrite(struct Cartridge* c, int64_t now, uint8_t lines, bool zs01Data);
bool cartridgeData(const struct Cartridge* c);
bool cartridgeId(const struct Cartridge* c, int64_t now);

#endif

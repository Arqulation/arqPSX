/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_JVS_H
#define ARC_JVS_H
#include <stdbool.h>
#include <stdint.h>

struct SaveState;

// The I/O boards on a JVS line (JAMMA's standard for them, 115200 baud), nearest first, bit by bit as the line has
// them. Times are in the clock of the processor at the other end.
enum { JVS_UNITS = 2, JVS_LONGEST = 256 };
struct Jvs {
	int64_t next;                // when the answer's next bit is due, 0 for none
	uint16_t size, given;        // of the answer
	uint16_t got;                // of the message that's coming
	uint8_t bitsIn, byteIn, bitsOut;
	bool escaped, hears;
	uint8_t address[JVS_UNITS];  // 0: none yet
	uint16_t coins[2];
	bool coinIn[2];
	uint8_t message[JVS_LONGEST], answer[2 * JVS_LONGEST + 8];
	// Not in the state:
	const char* names[JVS_UNITS];  // NULL: no such board
	int64_t bit;                 // how long one is
	uint8_t system;              // the switches, 1 for held
	uint16_t players[2];         // each one's first byte in the lower half
	uint16_t analog[8];
	bool log;
};

void jvsReset(struct Jvs* j);
void jvsSent(struct Jvs* j, int64_t now, bool level);  // a bit from the processor
bool jvsBit(struct Jvs* j);                            // the answer's next one, at `next`
// Byte by byte, for a processor whose serial port does the bits: a byte from it, and the answer's next one (with bit 8 set) or 0
void jvsByte(struct Jvs* j, uint8_t v);
uint16_t jvsTake(struct Jvs* j);
void jvsCoin(struct Jvs* j, int slot, bool in);
bool jvsReady(const struct Jvs* j);                    // what the sense line says: every board has its address
void jvsState(struct Jvs* j, struct SaveState* s);
void jvsLoaded(struct Jvs* j, int64_t now);

#endif

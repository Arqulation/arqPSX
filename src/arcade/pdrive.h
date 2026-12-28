/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_PDRIVE_H
#define ARC_PDRIVE_H
#include "h8300h.h"

#include <stdbool.h>
#include <stdint.h>

struct SaveState;

// Namco's P-DRIVE board, a JVS unit that runs a stepping motor: an H8/3002 at 14.7456 MHz with its own program. The
// JVS line is its first serial port, bit by bit; the motor's steps are its first timer's B pin, and its way port A's
// bit 2. Four sensors come in on the A and B pins of its second and third timers, which time how long each is
// covered; four more switches are port 7's lower bits. Times are its clock counts.
enum { PDRIVE_QUEUE = 512, PDRIVE_BIT = 128, PDRIVE_FLAG = 150, PDRIVE_TICK = 1024 };  // (FLAG: the steps of the pad that cover a sensor; TICK: the clocks a speed is for)
struct PDrive {
	struct H8 chip;
	int64_t at;                      // the CPU's cycle at its clock's 0
	int64_t lineAt;                  // when the bit that's going in started
	int64_t txStart;                 // when the byte that's coming out started, 0 for none
	int64_t flewAt;                  // in flight, when it was where pad says
	int32_t pad;                     // where the pad is, in 1/256 steps from the back
	int32_t speed;                   // how fast a punch sends it back, in 1/256 steps a tick (0: it isn't flying)
	uint16_t inHead, inCount, outHead, outCount;
	uint8_t in[PDRIVE_QUEUE], out[PDRIVE_QUEUE];
	uint8_t lineBit;                 // of the byte going in: 0 its start bit, 9 its stop
	uint8_t txBit, txByte;
	bool tx;                         // the line out, as last put
	uint8_t covered;                 // the sensors, a bit each (1: something is in front of it)
	uint8_t switches;                // port 7's, a bit each (1: on): the pad at the front, at the back
	uint8_t portA;                   // what the board put out on port A
	uint8_t spare;
	// Not in the state:
	const uint8_t* rom;
	uint32_t romSize;
	bool log;
};
void pdrivePower(struct PDrive* d);
void pdriveRun(struct PDrive* d, int64_t until);
void pdriveSend(struct PDrive* d, uint8_t v);       // a byte from the master, from the board's clock on
uint16_t pdriveTake(struct PDrive* d);              // 0x100 and the next byte of an answer, or 0
void pdrivePunch(struct PDrive* d, int32_t speed); // a punch, how hard as the speed it gives the pad
void pdriveState(struct PDrive* d, struct SaveState* s);

#endif

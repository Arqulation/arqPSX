/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_LANE_H
#define ARC_LANE_H
#include "h8300h.h"

#include <stdbool.h>
#include <stdint.h>

struct SaveState;

// The bowling machine's lane board (Namco's M139): an H8/3002 at 14.7456 MHz with its own program, on one wire to the
// C76's second serial port at 9600 baud. Times are its clock counts. Its pins, as the game's input test has them:
// sensors 1 to 4 are port B's bits 3 to 0, four slanted beams across the lane that it times; sensor 5 port A's bit 6,
// another beam whose time it reports too; 6 port 7's bit 5, the ball return's cam at its start; 7 port 7's bit 4, the
// ball coming in; port 7's bit 0 is a service switch that stops all (kept off). Low is on. Port B's bits 4 and 5 drive
// the cam's motor: 0,1 forward, 1,0 back.
enum { LANE_QUEUE = 64, LANE_BIT = 1536, LANE_IN_BIT = 1588 };  // (a bit as it sends them, and as the C76 does: 9600 and 9284 baud)
struct Lane {
	struct H8 chip;
	int64_t lineAt;                  // when the bit that's going in started
	int64_t txStart;                 // when the byte that's coming out started, 0 for none
	uint16_t inHead, inCount, outHead, outCount;
	uint8_t in[LANE_QUEUE], out[LANE_QUEUE];
	uint8_t lineBit;                 // of the byte going in: 0 its start bit, 9 its stop
	uint8_t txBit, txByte;
	int64_t throwAt;                 // when the ball last left the player's hand
	int64_t camAt;                   // up to when the cam has turned
	int64_t ballAt;                  // when the ball, sent back, reaches the player
	int32_t aim, drift, speed;       // the throw: across the lane at the first beams and sideways per step along it, in 1/256 mm; mm a second
	int32_t cam;                     // the ball return's cam, in clocks of turning from its switch
	bool tx;                         // the line out, as last put
	uint8_t ball;                    // where the ball is (LANE_...)
	uint8_t port7, portB, portA;     // what its sensors put on its pins
	uint8_t motor;                   // what it puts out on port B: bits 4 and 5 drive the cam's motor
	uint8_t spare[3];
	// Not in the state:
	const uint8_t* rom;
	uint32_t romSize;
	bool log;
};
enum { LANE_HAND, LANE_ROLLING, LANE_INSIDE, LANE_BACK };  // the ball: with the player, on the lane, in the machine, coming back
void lanePower(struct Lane* d);
void laneThrow(struct Lane* d, int32_t aim, int32_t drift, int32_t speed);  // the player rolls the ball, if it's there (aim and drift as above, 0 the middle and straight)
void laneRun(struct Lane* d, int64_t until);  // until its clock is there
void laneSend(struct Lane* d, uint8_t v);     // a byte from the C76, starting now
uint16_t laneTake(struct Lane* d);            // 0x100 and a byte it has sent, or 0
void laneState(struct Lane* d, struct SaveState* s);
#endif

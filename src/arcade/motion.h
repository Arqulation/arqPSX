/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_MOTION_H
#define ARC_MOTION_H
#include <stdint.h>

// The unit that watches the player's fists and feet on System 573's fighting cabinet: 48 beams in ten zones, over the
// serial port. What it says was worked out from what the game asks it and takes for an answer.
struct Psx;
struct SaveState;
struct Motion;
struct Motion* motionCreate(void);
void motionFree(struct Motion* m);
void motionReset(struct Motion* m);
// The zones broken, a bit each: the front's top left and right, middle left and right, bottom left and right,
// then the left side's outer and inner column, and the right's
void motionZones(struct Motion* m, uint32_t zones);
uint16_t motionLineRead(struct Psx* p, struct Motion* m, unsigned reg);
void motionLineWrite(struct Psx* p, struct Motion* m, unsigned reg, uint16_t v);
void motionRun(struct Psx* p, struct Motion* m);
void motionState(struct Psx* p, struct Motion* m, struct SaveState* s);

#endif

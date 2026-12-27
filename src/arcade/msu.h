/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_MSU_H
#define ARC_MSU_H
#include <stdbool.h>
#include <stdint.h>

// System 573's multisession unit (GXA25): a box of its own that links up to four cabinets over serial
// lines and plays each its song from the unit's disc. The later drum games won't start without one. What it
// does was worked out from the program on that disc; it's done here without running it, for one cabinet.
struct Psx;
struct SaveState;
struct Msu;
// NULL when the disc can't be read or isn't the unit's
struct Msu* msuCreate(const char* disc, bool standIn);
void msuFree(struct Msu* m);
void msuReset(struct Psx* p, struct Msu* m);
// The console's serial port, which the line is on: `reg` from 0 to 0xE
uint16_t msuLineRead(struct Psx* p, struct Msu* m, unsigned reg);
void msuLineWrite(struct Psx* p, struct Msu* m, unsigned reg, uint16_t v);
void msuRun(struct Psx* p, struct Msu* m);
// Adds n samples of its sound
void msuAudio(struct Msu* m, int64_t now, int16_t* samples, int n);
void msuState(struct Psx* p, struct Msu* m, struct SaveState* s);

#endif

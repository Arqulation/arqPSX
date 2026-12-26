/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_TWSOUND_H
#define ARC_TWSOUND_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct SaveState;
struct TwSound;

// Twinkle's sound board: a 68000 at 16 MHz with an RF5C400, whose sounds it takes from a hard disk of its own. The main
// board's way to it is 1 KB of RAM that both see. The times are in the PlayStation's CPU's cycles.
struct TwSound* twsCreate(int64_t now, const char* disk, char* problem, size_t size);  // NULL when it can't be, with why
void twsDestroy(struct TwSound* f);
void twsReset(struct TwSound* f, int64_t now);
void twsRun(struct TwSound* f, int64_t now);
uint8_t twsRead(struct TwSound* f, int64_t now, unsigned at);
void twsWrite(struct TwSound* f, int64_t now, unsigned at, uint8_t v);
// Adds its sound to n of the SPU's samples
void twsMix(struct TwSound* f, int64_t now, int16_t* samples, int n);
void twsState(struct TwSound* f, struct SaveState* s, int64_t now);

#endif

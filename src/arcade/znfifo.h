/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_ZNFIFO_H
#define ARC_ZNFIFO_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct SaveState;
struct ZnFifo;

// The sound that one game on Tecmo's boards adds: a Z80 at 4 MHz with a YMZ280B, and a queue of 1 KB each way between it
// and the PlayStation's CPU, whose cycles the times are.
struct ZnFifo* znoCreate(int64_t now);  // NULL when the set has none (or there's no memory)
void znoDestroy(struct ZnFifo* f);
void znoReset(struct ZnFifo* f, int64_t now);
void znoRun(struct ZnFifo* f, int64_t now);
void znoSend(struct ZnFifo* f, int64_t now, uint8_t v);
uint8_t znoTake(struct ZnFifo* f, int64_t now);
uint8_t znoStatus(struct ZnFifo* f, int64_t now);  // bit 1: there's something to take
// Adds its sound to n of the SPU's samples
void znoMix(struct ZnFifo* f, int64_t now, int16_t* samples, int n);
void znoState(struct ZnFifo* f, struct SaveState* s, int64_t now);

#endif

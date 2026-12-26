/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_ZNFM_H
#define ARC_ZNFM_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct SaveState;
struct ZnFm;

// The sound on Taito's FX-1A boards: a Z80 at 4 MHz with a YM2610B, and Taito's chip that carries nibbles between it and
// the PlayStation's CPU, whose cycles the times are.
struct ZnFm* znfCreate(int64_t now);  // NULL when the set has none (or there's no memory)
void znfDestroy(struct ZnFm* f);
void znfReset(struct ZnFm* f, int64_t now);
void znfRun(struct ZnFm* f, int64_t now);
// The CPU's side of Taito's chip: which of its places is next, and what's in it
void znfPlace(struct ZnFm* f, int64_t now, uint8_t v);
void znfWrite(struct ZnFm* f, int64_t now, uint8_t v);
uint8_t znfRead(struct ZnFm* f, int64_t now);
// Adds its sound to n of the SPU's samples
void znfMix(struct ZnFm* f, int64_t now, int16_t* samples, int n);
void znfState(struct ZnFm* f, struct SaveState* s, int64_t now);

#endif

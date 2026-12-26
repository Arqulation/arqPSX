/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_ZNQSOUND_H
#define ARC_ZNQSOUND_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct SaveState;
struct ZnQsound;

// The sound on Capcom's ZN boards, that of its own boards of the time: a Z80 at 8 MHz with a QSound chip. The times are
// the PlayStation's CPU's cycles.
struct ZnQsound* znqCreate(int64_t now);  // NULL when the set has none (or there's no memory)
void znqDestroy(struct ZnQsound* q);
void znqReset(struct ZnQsound* q, int64_t now);
void znqRun(struct ZnQsound* q, int64_t now);
// What the game asks of it
void znqSend(struct ZnQsound* q, int64_t now, uint8_t v);
// Adds its sound to n of the SPU's samples
void znqMix(struct ZnQsound* q, int64_t now, int16_t* samples, int n);
void znqState(struct ZnQsound* q, struct SaveState* s, int64_t now);

#endif

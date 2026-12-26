/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_ZNRAX_H
#define ARC_ZNRAX_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct SaveState;
struct ZnRax;

// The RAX sound board of Acclaim's with ROMs: an ADSP-2181 that streams from 8 MB of ROM. The times are in the CPU's cycles.
struct ZnRax* znrCreate(int64_t now);  // NULL when the set has none (or there's no memory)
void znrDestroy(struct ZnRax* r);
void znrReset(struct ZnRax* r, int64_t now);
void znrRun(struct ZnRax* r, int64_t now);
void znrSend(struct ZnRax* r, int64_t now, uint16_t v);
uint16_t znrTake(struct ZnRax* r, int64_t now);
// Adds its sound to n of the SPU's samples
void znrMix(struct ZnRax* r, int64_t now, int16_t* samples, int n);
void znrState(struct ZnRax* r, struct SaveState* s, int64_t now);

#endif

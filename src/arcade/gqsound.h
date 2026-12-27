/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_GQSOUND_H
#define ARC_GQSOUND_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct SaveState;
struct GqSound;

// The sound of Konami's GQ: a 68000 at 8 MHz with two 054539s, whose samples are in a ROM and in RAM that the PlayStation's CPU fills,
// and a TMS57002 for the effects. A 056800 is between the two CPUs. The times are in the PlayStation CPU's cycles.
enum { GQS_PCM = 0x380000 };

struct GqSound* gqsCreate(int64_t now);  // NULL when the set hasn't its files (or there's no memory)
void gqsDestroy(struct GqSound* g);
void gqsReset(struct GqSound* g, int64_t now);
void gqsHold(struct GqSound* g, int64_t now, bool on);  // the 68000's reset line
void gqsRun(struct GqSound* g, int64_t now);
uint8_t gqsRead(struct GqSound* g, int64_t now, unsigned reg);  // the 056800's side to the CPU
void gqsWrite(struct GqSound* g, int64_t now, unsigned reg, uint8_t v);
uint8_t gqsPcmRead(const struct GqSound* g, uint32_t at);
void gqsPcmWrite(struct GqSound* g, int64_t now, uint32_t at, uint8_t v);
void gqsMix(struct GqSound* g, int64_t now, int16_t* samples, int n);  // adds its sound to n of the SPU's samples
void gqsState(struct GqSound* g, struct SaveState* s, int64_t now);

#endif

/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_ZNZOOM_H
#define ARC_ZNZOOM_H
#include <stdbool.h>
#include <stdint.h>

struct SaveState;
struct ZnZoom;

// Taito's Zoom sound board, on their FX-1B boards: an MN10200 with Zoom's ZSG-2, whose voices go through a TMS57002 for
// the effects. The times are the PlayStation's CPU's cycles.
struct ZnZoom* znzCreate(int64_t now);  // NULL when the set has none (or there's no memory)
// The same with its program and its sounds in flash chips, held in reset at first
struct ZnZoom* znzCreateFlash(int64_t now, const uint8_t* program, uint32_t programSize, const uint8_t* samples, uint32_t samplesSize);
void znzHold(struct ZnZoom* z, int64_t now, bool on);
void znzDestroy(struct ZnZoom* z);
void znzReset(struct ZnZoom* z, int64_t now);
void znzRun(struct ZnZoom* z, int64_t now);
// The CPU's side: the memory that both see, the interrupt, and the registers with the levels
uint8_t znzRead(struct ZnZoom* z, int64_t now, uint8_t at);
void znzWrite(struct ZnZoom* z, int64_t now, uint8_t at, uint8_t v);
void znzAsk(struct ZnZoom* z, int64_t now);
void znzPlace(struct ZnZoom* z, uint8_t at);
void znzLevel(struct ZnZoom* z, int64_t now, uint16_t v);
// Adds its sound to n of the SPU's samples
void znzMix(struct ZnZoom* z, int64_t now, int16_t* samples, int n);
void znzState(struct ZnZoom* z, struct SaveState* s, int64_t now);

#endif

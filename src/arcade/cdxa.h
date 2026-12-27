/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_CDXA_H
#define ARC_CDXA_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct Psx;
struct SaveState;
struct Cdxa;

// System 12's CD board: an ATAPI drive with an SH7014 beside it, whose program the game puts in its memory, and which reads
// the disc for the game and plays the disc's ADPCM sound.
struct Cdxa* cdxaCreate(char* problem, size_t size, bool log);
void cdxaFree(struct Cdxa* x);
void cdxaReset(struct Cdxa* x, int64_t now);
void cdxaRun(struct Psx* p, struct Cdxa* x);
bool cdxaHas(uint32_t a);  // whether an address is the board's
uint16_t cdxaRead(struct Psx* p, struct Cdxa* x, uint32_t a);
void cdxaWrite(struct Psx* p, struct Cdxa* x, uint32_t a, uint16_t v, uint16_t mask);
void cdxaAudio(struct Cdxa* x, int16_t* samples, int n);
void cdxaState(struct Psx* p, struct Cdxa* x, struct SaveState* s);

#endif

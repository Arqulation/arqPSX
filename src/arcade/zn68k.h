/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_ZN68K_H
#define ARC_ZN68K_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct SaveState;
struct Zn68k;

// The sound of the ROM boards with a 68000: Raizing's, at 12 MHz with a YMF271, and Atlus's, at 10 MHz with a YMZ280B.
// The PlayStation's CPU, whose cycles the times are, has one way to it: a byte or a word that's left for it.
struct Zn68k* zn6Create(int64_t now, bool atlus);  // NULL when the set has none (or there's no memory)
void zn6Destroy(struct Zn68k* f);
void zn6Reset(struct Zn68k* f, int64_t now);
void zn6Run(struct Zn68k* f, int64_t now);
void zn6Send(struct Zn68k* f, int64_t now, uint16_t v);
void zn6Ask(struct Zn68k* f, int64_t now);  // Raizing's: an interrupt
// Adds its sound to n of the SPU's samples
void zn6Mix(struct Zn68k* f, int64_t now, int16_t* samples, int n);
void zn6State(struct Zn68k* f, struct SaveState* s, int64_t now);

#endif

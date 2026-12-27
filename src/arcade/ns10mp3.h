/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_NS10MP3_H
#define ARC_NS10MP3_H
#include <stdbool.h>
#include <stdint.h>

// System 10's ROM board with music, MEM(P3): a TMP95C061 with 8 MB of memory, where the game puts its program and the
// music, and an MP3 decoder (LC82310) the program feeds.
struct Ns10Mp3;
struct SaveState;
struct Ns10Mp3* ns10Mp3Create(bool log);
void ns10Mp3Free(struct Ns10Mp3* m);
void ns10Mp3Reset(struct Ns10Mp3* m, int64_t now);
uint16_t ns10Mp3Read(struct Ns10Mp3* m, int64_t now, uint32_t a);  // at 1F300000 to 1F33FFFF
void ns10Mp3Write(struct Ns10Mp3* m, int64_t now, uint32_t a, uint16_t v, uint16_t mask);
void ns10Mp3Aim(struct Ns10Mp3* m, uint16_t x, uint16_t y);  // 10 bits each
void ns10Mp3Audio(struct Ns10Mp3* m, int64_t now, int16_t* samples, int n);  // adds its sound
void ns10Mp3State(struct Ns10Mp3* m, struct SaveState* s, int64_t now);

#endif

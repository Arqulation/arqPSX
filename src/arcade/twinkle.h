/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_TWINKLE_H
#define ARC_TWINKLE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct Psx;
struct SaveState;

// Konami's Twinkle: a SCSI CD-ROM drive, a sound board with a hard disk, a security cartridge, a clock, and an external
// player for the film behind the picture, which is only answered for: its film isn't shown. The calls are as board.h has them
bool twinkleStart(struct Psx* p, char* problem, size_t size);
void twinkleStop(struct Psx* p);
void twinkleReset(struct Psx* p);
void twinkleState(struct Psx* p, struct SaveState* s);
void twinkleRun(struct Psx* p);
bool twinkleExpired(const struct Psx* p);
void twinkleClock(struct Psx* p, int64_t now);
uint16_t twinkleRead(struct Psx* p, uint32_t a);
void twinkleWrite(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask);
void twinkleAudio(struct Psx* p, int16_t* samples, int n);
void twinkleInput(struct Psx* p, int player, uint32_t held);
// How far player n's (0 or 1) turntable has turned, of 256 to a turn
void twinkleTurn(struct Psx* p, int player, int moved);
// The oldest sets' player is on the CPU's own second serial port (reg: 0, 4, 8, 10 or 14)
bool twinkleHasLine(const struct Psx* p);
uint16_t twinkleLineRead(struct Psx* p, unsigned reg);
void twinkleLineWrite(struct Psx* p, unsigned reg, uint16_t v);
void twinkleDmaPump(struct Psx* p);
int64_t twinkleSettingsDirty(const struct Psx* p);
bool twinkleSaveSettings(struct Psx* p, const char* path);
bool twinkleLoadSettings(struct Psx* p, const char* path);

#endif

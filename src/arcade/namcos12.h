/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_NAMCOS12_H
#define ARC_NAMCOS12_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct Psx;
struct SaveState;

// Namco's System 12: System 11's successor. An H8/3002 looks after the controls, the clock and the sound, on the
// same C352; the two processors share 64 KB of RAM, of which the PlayStation sees 16. The game's ROMs come in
// through a window of 2 MB, or by DMA from anywhere in them.
bool sys12Start(struct Psx* p, char* problem, size_t size);
void sys12Stop(struct Psx* p);
void sys12Reset(struct Psx* p);
void sys12State(struct Psx* p, struct SaveState* s);
// Runs the H8 up to now; and the picture's end, and the next one's start
void sys12Run(struct Psx* p);
void sys12Vblank(struct Psx* p, bool in);
uint16_t sys12Read(struct Psx* p, uint32_t a);
void sys12Write(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask);
// The DMA channel its ROMs are on: a transfer starts, and its next word
void sys12DmaStart(struct Psx* p);
uint32_t sys12DmaWords(const struct Psx* p);  // how many are left in the ROM
uint32_t sys12DmaWord(struct Psx* p);
void sys12Audio(struct Psx* p, int16_t* samples, int n);
// As in namcos11.h
void sys12Input(struct Psx* p, int player, uint32_t held);
// A wheel or pedal, from 0 to 0x3FF
void sys12Analog(struct Psx* p, int channel, uint16_t value);
bool sys12HasGuns(const struct Psx* p);
void sys12Gun(struct Psx* p, int player, float x, float y);
int64_t sys12SettingsDirty(const struct Psx* p);
bool sys12SaveSettings(struct Psx* p, const char* path);
bool sys12LoadSettings(struct Psx* p, const char* path);
// Its clock's time, in seconds since 1970 as they'd be here
void sys12Clock(struct Psx* p, int64_t now);

#endif

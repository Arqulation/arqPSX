/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_NAMCOS11_H
#define ARC_NAMCOS11_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct Psx;
struct SaveState;

// Namco's System 11: a PlayStation with 4 MB of RAM and its game in a ROM where the BIOS would be. A C76 (an M37702)
// looks after the controls and plays the sound on a C352; the two processors share 32 KB of RAM. Up to 32 MB
// more of ROM comes in through eight windows, the settings are in an EEPROM, and a key chip has to answer.
bool sys11Start(struct Psx* p, char* problem, size_t size);
void sys11Stop(struct Psx* p);
void sys11Reset(struct Psx* p);
void sys11State(struct Psx* p, struct SaveState* s);
// Runs the C76 up to now
void sys11Run(struct Psx* p);
uint16_t sys11Read(struct Psx* p, uint32_t a);
void sys11Write(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask);
void sys11Audio(struct Psx* p, int16_t* samples, int n);
// Player n's (0 to 3) lever and buttons held, as in sys573.h
void sys11Input(struct Psx* p, int player, uint32_t held);
void sys11Analog(struct Psx* p, int channel, uint8_t value);
// Whether it has light guns, and where player n's (0 or 1) gun points, from 0 to 1 across and down the picture
bool sys11HasGuns(const struct Psx* p);
void sys11Gun(struct Psx* p, int player, float x, float y);
// Whether it's the bowling game, and how player 1 would roll the ball now (from -1 to 1: left to right of the lane's
// middle, slower to faster, curving left to right), which button 2 does
bool sys11HasLane(const struct Psx* p);
void sys11Bowl(struct Psx* p, float across, float faster, float curve);
// The EEPROM: cycles since its last change, 0 when it's as saved
int64_t sys11SettingsDirty(const struct Psx* p);
bool sys11SaveSettings(struct Psx* p, const char* path);
bool sys11LoadSettings(struct Psx* p, const char* path);

#endif

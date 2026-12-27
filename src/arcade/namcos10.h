/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_NAMCOS10_H
#define ARC_NAMCOS10_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct Psx;
struct SaveState;

// Namco's System 10: a console's chips at one and a half times its CPU's clock, a ROM board of flash whose words it
// descrambles, and for some games a CD-ROM drive or a board with more inputs. The calls are as board.h has them
bool sys10Start(struct Psx* p, char* problem, size_t size);
void sys10Stop(struct Psx* p);
void sys10Reset(struct Psx* p);
bool sys10Expired(const struct Psx* p);  // the watchdog has waited too long
void sys10State(struct Psx* p, struct SaveState* s);
void sys10Run(struct Psx* p);
uint16_t sys10Read(struct Psx* p, uint32_t a);
void sys10Write(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask);
// Its DMA channel: from the drive, whose words go as it has them, or from the ROM board
bool sys10DmaFromDrive(const struct Psx* p);
void sys10DmaPump(struct Psx* p);
uint32_t sys10DmaWord(struct Psx* p);
void sys10Audio(struct Psx* p, int16_t* samples, int n);
void sys10Input(struct Psx* p, int player, uint32_t held);
void sys10Analog(struct Psx* p, int n, uint16_t value);  // 1 to 8: the sticks' ways, 10 bits
void sys10Roll(struct Psx* p, int player, int x, int y);  // a trackball, by counts
bool sys10HasBalls(const struct Psx* p);
bool sys10HasGuns(const struct Psx* p);
void sys10Gun(struct Psx* p, int player, float x, float y);
int64_t sys10SettingsDirty(const struct Psx* p);
bool sys10SaveSettings(struct Psx* p, const char* path);
bool sys10LoadSettings(struct Psx* p, const char* path);

#endif

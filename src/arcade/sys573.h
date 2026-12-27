/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_SYS573_H
#define ARC_SYS573_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct Psx;

// Konami's System 573: a PlayStation with 4 MB of RAM, whose expansion bus has 16 MB of flash, a clock with
// battery RAM, the cabinet's ports, an ATAPI CD-ROM drive and a security cartridge. The loaded game
// (arcGame) is put on it: its BIOS copied, its flash used in place. False with the reason in problem.
bool sys573Start(struct Psx* p, char* problem, size_t size);
void sys573Stop(struct Psx* p);
void sys573Reset(struct Psx* p);

// Puts one of arcGame's discs in the drive, -1 for none. Until that's done it has the one that installs the game while
// the flash is blank, and from the next start on the one it runs with.
bool sys573Disc(struct Psx* p, int n);
int sys573DiscAt(const struct Psx* p);
// Whether it reads players' PlayStation memory cards, which are then the console's two
bool sys573Cards(const struct Psx* p);
// Whether there's no game in the flash yet: it installs itself from its disc first
bool sys573Blank(const struct Psx* p);

// Player n's (0 to 3) lever and buttons held
enum {
	SYS573_LEFT = 1, SYS573_RIGHT = 2, SYS573_UP = 4, SYS573_DOWN = 8,
	SYS573_BUTTON1 = 0x10, SYS573_BUTTON2 = 0x20, SYS573_BUTTON3 = 0x40, SYS573_START = 0x80,
	SYS573_BUTTON4 = 0x100, SYS573_BUTTON5 = 0x200, SYS573_BUTTON6 = 0x800,
	SYS573_COIN = 0x1000, SYS573_SERVICE = 0x2000, SYS573_TEST = 0x4000,
	SYS573_BUTTON7 = 0x10000, SYS573_BUTTON8 = 0x20000, SYS573_BUTTON9 = 0x40000, SYS573_BUTTON10 = 0x80000,
	SYS573_LEFT2 = 0x100000, SYS573_RIGHT2 = 0x200000, SYS573_UP2 = 0x400000, SYS573_DOWN2 = 0x800000,  // a second lever
};
// Its save state: all but what's in the flash and the cards, which is as a disc's or a hard disk's is
struct SaveState;
void sys573State(struct Psx* p, struct SaveState* s);
// Its clock put to a time, in seconds since 1970, but for how far off the game has set it
void sys573Clock(struct Psx* p, int64_t now);
// What it keeps when it's off. The settings are the battery RAM, how far the clock is off and what the
// cartridges hold; the flash is what's installed in it and in the cards. The dirty calls give 0 when
// nothing has changed since it was last saved or loaded, else the cycles since the last change. False when a file can't be read or isn't this game's.
int64_t sys573SettingsDirty(const struct Psx* p);
bool sys573SaveSettings(struct Psx* p, const char* path);
bool sys573LoadSettings(struct Psx* p, const char* path);
int64_t sys573FlashDirty(const struct Psx* p);
bool sys573SaveFlash(struct Psx* p, const char* path);
bool sys573LoadFlash(struct Psx* p, const char* path);
void sys573Input(struct Psx* p, int player, uint32_t held);
// The fishing rod's reel turned by so much
void sys573Reel(struct Psx* p, int moved);
// Player n's (0 or 1) guitar's effect knob, at one of 4 places
void sys573Knob(struct Psx* p, int player, int at);
// A channel (0 to 3) of the converter the cabinet's wheels, pedals and sticks are on
void sys573Analog(struct Psx* p, int channel, uint8_t value);

// The expansion bus, 0x1F000000-0x1F7FFFFF: 16 bits wide, `a` even
uint16_t sys573Read(struct Psx* p, uint32_t a);
void sys573Write(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask);
// The CD-ROM drive: what's due by now, and the DMA channel's words it has ready
void sys573Run(struct Psx* p);
void sys573DmaPump(struct Psx* p);
// Whether there's a security cartridge in the slot
bool sys573Cartridge(const struct Psx* p);
// The console's serial port, when a unit is on it (msu.h, motion.h): `reg` from 0 to 0xE
bool sys573HasLine(const struct Psx* p);
uint16_t sys573LineRead(struct Psx* p, unsigned reg);
void sys573LineWrite(struct Psx* p, unsigned reg, uint16_t v);
// Adds the drive's sound to n samples
void sys573Audio(struct Psx* p, int16_t* samples, int n);

// The buttons for six pads or sensors in two columns, as they lie on a pad: the top ones its shoulders. The left
// column's from the top, then the right's
static const uint8_t sys573Columns[6] = { 5, 3, 1, 6, 4, 2 };

#endif

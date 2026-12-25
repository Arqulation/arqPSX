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

// Player n's (0 or 1) lever and buttons held
enum {
	SYS573_LEFT = 1, SYS573_RIGHT = 2, SYS573_UP = 4, SYS573_DOWN = 8,
	SYS573_BUTTON1 = 0x10, SYS573_BUTTON2 = 0x20, SYS573_BUTTON3 = 0x40, SYS573_START = 0x80,
	SYS573_BUTTON4 = 0x100, SYS573_BUTTON5 = 0x200, SYS573_BUTTON6 = 0x800,
	SYS573_COIN = 0x1000, SYS573_SERVICE = 0x2000, SYS573_TEST = 0x4000,
};
void sys573Input(struct Psx* p, int player, uint32_t held);
void sys573Analog(struct Psx* p, int channel, uint8_t value);

// The expansion bus, 0x1F000000-0x1F7FFFFF: 16 bits wide, `a` even
uint16_t sys573Read(struct Psx* p, uint32_t a);
void sys573Write(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask);
// The CD-ROM drive: what's due by now, and the DMA channel's words it has ready
void sys573Run(struct Psx* p);
void sys573DmaPump(struct Psx* p);
// Whether there's a security cartridge in the slot
bool sys573Cartridge(const struct Psx* p);
// Adds the drive's sound to n samples
void sys573Audio(struct Psx* p, int16_t* samples, int n);

#endif

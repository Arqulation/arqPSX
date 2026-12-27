/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_FLASH_H
#define ARC_FLASH_H
#include <stdbool.h>
#include <stdint.h>

// A flash chip of 16 bits that takes Intel's commands. The times are in the CPU's cycles.
struct Flash {
	uint8_t* data;     // the low byte first; not in the state, nor is what follows but for the last two
	uint32_t size;     // a power of 2
	uint16_t maker, device;
	bool boot;         // its first blocks are smaller: 16, 8, 8 and 96 KB, then 128; otherwise all are 64
	bool large;        // or all are 128
	int64_t readyAt;
	uint8_t mode;
};
void flashReset(struct Flash* c);
uint16_t flashRead(const struct Flash* c, int64_t now, uint32_t a);
// Whether the next word given to it changes what it holds: one to put there, or an erasing's second
bool flashWrites(const struct Flash* c);
// Whether what it holds may have changed. Erasing takes its real time only when exact, as nobody has to wait for it otherwise
bool flashWrite(struct Flash* c, int64_t now, uint32_t a, uint16_t v, bool exact);
void flashLoaded(struct Flash* c, int64_t now);

#endif

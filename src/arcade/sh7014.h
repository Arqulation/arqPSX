/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_SH7014_H
#define ARC_SH7014_H
#include <stdbool.h>
#include <stdint.h>

struct SaveState;

// Hitachi's SH7014: an SH-2 with its own interrupts, DMA, serial lines and timers around it, written from its manual. What
// one board's program doesn't use isn't here: the converter, the watchdog, serial input, and the timers' pins.
// (Arqulators' SH-2 is the Saturn's SH7095, with that machine's bus and parts built in.)
struct Sh7014Dma {
	uint32_t from, to, count, control;
	int64_t doneAt;                 // 0: it isn't at work by itself
};
struct Sh7014Timer {
	int64_t at;                     // when its count was 0, had it always run as now
	uint16_t count;                 // while it stands
	bool on;
};
struct Sh7014 {
	uint32_t r[16], pc, pr, gbr, vbr, mach, macl, sr;
	int64_t clock;                  // its cycles since the reset
	int64_t due;                    // when a part of it does something next
	int64_t byteAt;                 // when the serial line's byte is out, 0: it rests
	uint64_t asked[3];              // the interrupts from vector 0 on
	struct Sh7014Dma dma[2];
	struct Sh7014Timer timer[3], match[2];
	uint8_t shifting;               // the byte that's going out
	bool asleep, check;             // check: an interrupt may be taken now
	uint8_t io[0x800], cache[0x1000];  // FFFF8000 on; and the cache's memory, big-endian
};
struct Sh7014Bus {
	uint8_t* ram;                   // from 0 on, big-endian, a power of two long
	uint32_t ramMask;
	uint16_t (*read)(uint32_t a);   // 16 bits of what isn't RAM
	void (*write)(uint32_t a, uint16_t v, uint16_t mask);
	void (*sent)(uint8_t v);        // the first serial line's bytes, with the clock from outside
	int64_t byteUp, byteDown;       // a byte takes byteUp / byteDown cycles
	bool log;
};

void sh7014Power(struct Sh7014* c, const struct Sh7014Bus* bus);  // (its first address and stack are read at 0)
void sh7014Run(struct Sh7014* c, const struct Sh7014Bus* bus, int64_t until);
void sh7014State(struct Sh7014* c, struct SaveState* s);
void sh7014Loaded(struct Sh7014* c);

#endif

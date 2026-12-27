/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_LINE_H
#define ARC_LINE_H
#include <stdbool.h>
#include <stdint.h>

// The console's serial port (SIO1) with something on it, for System 573's units: what they send waits here and
// gets to the port's 8-byte FIFO a byte at a time, while the game lets it.
struct Psx;
enum { LINE = 4096 };
struct Line {
	uint8_t bytes[LINE];
	uint32_t in, out;                    // (counts: what's in it, and what has got to the port)
	uint32_t read;                       // what the game has taken of that
	int64_t byteAt, sentAt;              // when the next gets there; when the game's last byte is through
	int32_t byteTime;                    // CPU cycles to a byte
	bool irq;
};
void lineReset(struct Line* l, int32_t byteTime);
// How many bytes are on their way, and one more
static inline uint32_t lineWaiting(const struct Line* l) {
	return l->in - l->out;
}
void linePut(struct Psx* p, struct Line* l, uint8_t v);
void lineRun(struct Psx* p, struct Line* l);
// `reg` is from 0 to 0xE. A write of 0 is a byte the game sends: it's the caller's to take
uint16_t lineRead(struct Psx* p, struct Line* l, unsigned reg);
void lineWrite(struct Psx* p, struct Line* l, unsigned reg, uint16_t v);
// After a state is loaded
void lineLoaded(struct Psx* p, struct Line* l, int32_t byteTime);

#endif

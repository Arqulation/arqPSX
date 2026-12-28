/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_TMP95C061_H
#define ARC_TMP95C061_H
#include "tlcs900.h"

#include <stdbool.h>
#include <stdint.h>

// Toshiba's TMP95C061 microcontroller, as System 10's input board uses it: the TLCS-900/H with its timers, converter,
// interrupts and micro DMA; and its MP3 ROM board too, with more memory. Of its two serial lines one may have somebody at the other end.
struct Tmp95 {
	struct Tlcs900 cpu;
	int64_t clock;        // since the power came
	int64_t counted;      // the clock its timers and converter have been brought to, and when the next of them has something to say
	int64_t due;
	uint64_t asked;       // the interrupts, a bit for each vector (vector / 4)
	uint32_t prescaler;
	uint32_t converts;    // clocks the converter still needs, 0 at rest
	uint32_t sends, receives;  // clocks until a byte has gone or come on the first serial line, 0 at rest
	uint16_t comes;       // the one that's coming, with bit 8 set
	uint8_t received;
	uint16_t count[6];    // timers 0 to 3 (8 bits), 4 and 5 (16 bits)
	uint16_t values[4];
	uint8_t reg[128];     // its registers as written
};
struct Tmp95Bus {
	uint8_t* ram;         // at 3000 to 7FFF, and again at each 8000 after
	uint8_t* low;         // at 0100 to 2FFF
	uint16_t (*analog)(unsigned channel);  // 10 bits
	// another board's, when memory is set: where an address's memory is, or NULL for what read and write know
	uint8_t* (*memory)(uint32_t a);
	uint8_t (*read)(uint32_t a);
	void (*write)(uint32_t a, uint8_t v);
	uint8_t (*in)(unsigned port);          // the ports' pins, by their register
	void (*out)(unsigned port, uint8_t v);
	void (*send)(uint8_t v);               // the serial line, when there: a byte has gone out
	uint16_t (*receive)(void);             // the next one for the chip, with bit 8 set, or 0
	uint32_t vectors;
	bool wide;                             // 16 bits at a time
	bool second;                           // the serial line is the second, not the first
};
enum { TMP95_P7 = 0x13, TMP95_P8 = 0x18, TMP95_PA = 0x1E, TMP95_PB = 0x1F, TMP95_INT5 = 0x30 };

void tmp95Power(struct Tmp95* c, const struct Tmp95Bus* bus);
void tmp95Run(struct Tmp95* c, const struct Tmp95Bus* bus, int64_t until);
void tmp95Ask(struct Tmp95* c, unsigned interrupt);
void tmp95Loaded(struct Tmp95* c, const struct Tmp95Bus* bus);  // after a state is put back

#endif

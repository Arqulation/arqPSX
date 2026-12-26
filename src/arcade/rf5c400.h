/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_RF5C400_H
#define ARC_RF5C400_H
#include <stdbool.h>
#include <stdint.h>

// Ricoh's RF5C400: 32 voices of 16 or 8 bits from up to 16M words, at a 384th of its clock
enum { RF5C400_WORDS = 0x1000000 };
struct RfVoice {
	uint16_t reg[32];
	uint64_t at;          // the word it plays, 16 bits of fraction below
	int32_t level, step;  // its envelope: 1 << 30 is all of it
	uint8_t stage;
};
struct Rf5c400 {          // all of it is a board's state
	struct RfVoice voices[32];
	uint32_t address;     // for the CPU's way to its memory
	uint16_t data, control;
	uint8_t asked;        // the voice whose place is asked for
};

void rf5c400Power(struct Rf5c400* c);
void rf5c400Loaded(struct Rf5c400* c);
uint16_t rf5c400Read(struct Rf5c400* c, const uint16_t* memory, unsigned reg);
void rf5c400Write(struct Rf5c400* c, uint16_t* memory, unsigned reg, uint16_t v);
void rf5c400Sample(struct Rf5c400* c, const uint16_t* memory, int32_t out[2]);

#endif

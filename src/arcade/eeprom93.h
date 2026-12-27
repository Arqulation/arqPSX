/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_EEPROM93_H
#define ARC_EEPROM93_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// A 93C46 EEPROM of 64 words, which hold a board's settings
enum { EEPROM93_WORDS = 64 };
struct Eeprom93 {
	uint16_t data[EEPROM93_WORDS];
	uint32_t shift;
	uint8_t bits;            // how many of a command have come, from its start bit on
	bool select, clock, in, out, writable;
	uint8_t giving;          // bits left to read out
	uint16_t word;
};

// Its three lines; gives whether what it holds may have changed
bool eeprom93Lines(struct Eeprom93* e, bool in, bool select, bool clock);
void eeprom93Reset(struct Eeprom93* e);
// As it's delivered: from the set's file, high bytes first, or empty
void eeprom93Fill(struct Eeprom93* e, const uint8_t* data, size_t size);
void eeprom93Loaded(struct Eeprom93* e);

#endif

/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_NAMCO_H
#define ARC_NAMCO_H
#include "c352.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct SaveState;

// What Namco's System 11 and System 12 have in common: a C352 for the sound, an EEPROM for the settings, and
// controls that MAME's lists describe.

enum { NAMCO_RING = 4096, NAMCO_EEPROM = 0x800 };

struct NamcoVoices {
	struct C352 chip;
	int64_t at;  // the CPU's cycle at its next sample
	// Not in the state as they are:
	int16_t ring[NAMCO_RING][2];
	uint32_t made, taken;
	int32_t half[2];  // the first of two samples, which make one of the SPU's
	bool hasHalf;
	const uint8_t* samples;
	uint32_t size;
};
void namcoVoicesReset(struct NamcoVoices* v, int64_t now);
void namcoVoicesTo(struct NamcoVoices* v, int64_t now);
uint16_t namcoVoicesRead(struct NamcoVoices* v, int64_t now, unsigned reg);
void namcoVoicesWrite(struct NamcoVoices* v, int64_t now, unsigned reg, uint16_t data, uint16_t mask);
// Adds what it has made to n of the SPU's samples
void namcoVoicesMix(struct NamcoVoices* v, int16_t* samples, int n);
// The sound that's made and not yet taken; and, after a state is put back, the chip and its time
void namcoVoicesKept(struct NamcoVoices* v, struct SaveState* s);
void namcoVoicesLoaded(struct NamcoVoices* v, int64_t now);

struct NamcoEeprom {
	uint8_t data[NAMCO_EEPROM];
	int64_t busy, changedAt;
	uint8_t last;
	bool dirty;
};
uint8_t namcoEepromRead(const struct NamcoEeprom* e, int64_t now, uint32_t at);
void namcoEepromWrite(struct NamcoEeprom* e, int64_t now, uint32_t at, uint8_t data);
void namcoEepromLoaded(struct NamcoEeprom* e, int64_t now);
int64_t namcoEepromDirty(const struct NamcoEeprom* e, int64_t now);
bool namcoEepromSave(struct NamcoEeprom* e, const char* magic, const char* path);
bool namcoEepromLoad(struct NamcoEeprom* e, const char* magic, const char* path);

// The port called tag: its bits as they rest (rest, where the list has none), but for those of what's held; analog
// is what a wheel or a pedal there gives
uint32_t namcoPort(const char* tag, uint32_t rest, const uint32_t held[4], uint32_t analog);

#endif

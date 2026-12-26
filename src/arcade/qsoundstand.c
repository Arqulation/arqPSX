/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// QSound's core takes three kinds of tables out of the DSP's own program (dl-1425.bin, in qsound.zip): how loud a
// voice is on each side at each place, the filters that make the wide sound, and the ADPCM steps. FBNeo's sets
// come without that file, so these stand in for it. None of the numbers is from the chip's ROM: with them the
// notes, their loudness, their place and the echo are there, and the wide sound isn't.

#include "qsoundstand.h"

#include <math.h>
#include <string.h>

enum {
	PLACES = 0x110, PLACES_SIDE = 98,  // four tables: the left's dry and wet volumes, then the right's
	STEPS = 0x9DC,
	FILTERS = 0xD53, FILTER_TAPS = 95, FILTER_COUNT = 5,
	SHORT_LEFT = 0xF73, SHORT_RIGHT = 0xFA4, SHORT_TAPS = 44,
};
#define ONE (-16384)  // (the program subtracts what it multiplies)

void qsoundStandIn(uint16_t dsp[0x1000]) {
	memset(dsp, 0, 0x1000 * sizeof(*dsp));
	// 33 places from the left to the right at the same power, and the second set
	// of places that games use, 48 further on, the same
	for (int i = 0; i < PLACES_SIDE; i++) {
		int const at = i < 48 ? i : i - 48;
		double const right = (at > 32 ? 32 : at) / 32.0;
		dsp[PLACES + i] = (uint16_t) (int16_t) lround(ONE * sqrt(1.0 - right));
		dsp[PLACES + 2 * PLACES_SIDE + i] = (uint16_t) (int16_t) lround(ONE * sqrt(right));
	}
	// Yamaha's ADPCM steps, 0.9 to 2.4 (the YM2608's manual), in 64ths
	static const uint8_t steps[8] = { 58, 58, 58, 58, 77, 102, 128, 154 };
	for (int i = 0; i < 8; i++) {
		dsp[STEPS + 8 + i] = steps[i];
		dsp[STEPS + 7 - i] = steps[i];
	}
	// Filters that pass their newest input alone, for the echo, which goes through the right one
	for (int i = 0; i < FILTER_COUNT; i++) {
		dsp[FILTERS + (i + 1) * FILTER_TAPS - 1] = (uint16_t) ONE;
	}
	dsp[SHORT_LEFT + SHORT_TAPS - 1] = dsp[SHORT_RIGHT + SHORT_TAPS - 1] = (uint16_t) ONE;
}

/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/eeprom93.h"

#include "psx.h"

#include <string.h>

bool eeprom93Lines(struct Eeprom93* e, bool in, bool select, bool clock) {
	bool changed = false;
	if (!select) {
		e->bits = e->giving = 0;
		e->shift = 0;
		e->out = true;  // (never busy)
	} else if (clock && !e->clock) {
		if (e->giving) {
			e->out = e->word >> --e->giving & 1;
			if (!e->giving) {  // (on to the next word while it's clocked)
				e->shift = (e->shift + 1) & (EEPROM93_WORDS - 1);
				e->word = e->data[e->shift];
				e->giving = 16;
			}
		} else if (e->bits || in) {
			e->shift = e->shift << 1 | in;
			e->bits++;
			unsigned const op = e->bits >= 9 ? e->shift >> (e->bits - 3) & 3 : 0, at = e->bits >= 9 ? e->shift >> (e->bits - 9) & 63 : 0;
			bool const all = op == 0 && at >> 4 == 1;
			if (e->bits == 9 && op == 2) {
				e->shift = at;
				e->word = e->data[at];
				e->giving = 16;
				e->out = false;
			} else if (e->bits == 9 && op == 3) {
				if (e->writable) e->data[at] = 0xFFFF, changed = true;
				e->bits = 0, e->shift = 0;
			} else if (e->bits == 9 && op == 0 && !all) {
				if (at >> 4 == 2 && e->writable) memset(e->data, 0xFF, sizeof e->data), changed = true;
				if (at >> 4 == 3) e->writable = true;
				if (at >> 4 == 0) e->writable = false;
				e->bits = 0, e->shift = 0;
			} else if (e->bits == 25) {  // (a word to write, or to write everywhere)
				for (int i = 0; i < EEPROM93_WORDS && e->writable; i++) if (all || i == (int) at) e->data[i] = (uint16_t) e->shift, changed = true;
				e->bits = 0, e->shift = 0;
			}
		}
	}
	e->select = select, e->clock = clock, e->in = in;
	return changed;
}

void eeprom93Reset(struct Eeprom93* e) {
	e->select = e->clock = e->writable = false;
	e->bits = e->giving = 0;
	e->out = true;
}
void eeprom93Fill(struct Eeprom93* e, const uint8_t* data, size_t size) {
	for (int i = 0; i < EEPROM93_WORDS; i++) e->data[i] = size >= 2 * EEPROM93_WORDS ? (uint16_t) (data[2 * i] << 8 | data[2 * i + 1]) : 0xFFFF;
}
void eeprom93Loaded(struct Eeprom93* e) {
	STATE_BOOLS(&e->select, &e->clock, &e->in, &e->out, &e->writable);
	if (e->bits > 24) e->bits = 0;
	if (e->giving > 16) e->giving = 0;
	if (e->giving) e->shift &= EEPROM93_WORDS - 1;
}

/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include "psx.h"

// GameShark codes, run at the start of each frame. A code is an address word, its type in the top
// byte, and a 16-bit value: 12 hex digits, whatever separates them in the code's text.
struct Code {
	uint32_t address;
	uint16_t value;
};

struct Cheat {
	bool enabled, armed;  // armed: a C0 code's condition has been met
	int count;
	struct Code* codes;
};

static struct Cheat* cheats;
static unsigned cheatCount;

void cheatReset(void) {
	for (unsigned i = 0; i < cheatCount; i++) free(cheats[i].codes);
	free(cheats);
	cheats = NULL;
	cheatCount = 0;
}

// The value of the count hex digits from c on, past whatever separates them. c moves past them.
static uint32_t hexDigits(const char** c, int count) {
	char word[9];
	int n = 0;
	for (; n < count && **c; ++*c) {
		if (isxdigit((unsigned char) **c)) word[n++] = **c;
	}
	word[n] = 0;
	return (uint32_t) strtoul(word, NULL, 16);
}

bool cheatSet(unsigned index, bool enabled, const char* text) {
	size_t n = 0;
	for (const char* c = text; *c; c++) {
		if (isxdigit((unsigned char) *c)) {
			n++;
		} else if (isalnum((unsigned char) *c) || *c == '?') {
			return false;  // a value still to fill in
		}
	}
	if (!n || n % 12 || n / 12 > INT_MAX) return false;
	if (index >= cheatCount) {
		struct Cheat* more = realloc(cheats, (index + 1) * sizeof *more);
		if (!more) return false;
		memset(more + cheatCount, 0, (index + 1 - cheatCount) * sizeof *more);
		cheats = more;
		cheatCount = index + 1;
	}
	struct Cheat* c = &cheats[index];
	free(c->codes);
	c->count = (int) (n / 12);
	c->codes = malloc((size_t) c->count * sizeof *c->codes);
	if (!c->codes) {
		c->count = 0;
		return false;
	}
	for (int i = 0; i < c->count; i++) {
		c->codes[i].address = hexDigits(&text, 8);
		c->codes[i].value = (uint16_t) hexDigits(&text, 4);
	}
	c->enabled = enabled;
	c->armed = false;
	return true;
}

static uint8_t read8(struct Psx* p, uint32_t a) {
	return p->ram[a & p->ramMask];
}

static uint16_t read16(struct Psx* p, uint32_t a) {
	return (uint16_t) (read8(p, a) | read8(p, a + 1) << 8);
}

static void write8(struct Psx* p, uint32_t a, uint32_t v) {
	a &= p->ramMask;
	if (p->ram[a] == (uint8_t) v) return;
	p->ram[a] = (uint8_t) v;
	p->dmaWriting = true;
	psxCodeWrite(p, a);
	p->dmaWriting = false;
}

static void write16(struct Psx* p, uint32_t a, uint32_t v) {
	write8(p, a, v);
	write8(p, a + 1, v >> 8);
}

// The code after the one at i (slides and copies take two lines).
static int next(const struct Cheat* c, int i) {
	uint32_t type = c->codes[i].address >> 24;
	return i + (type == 0x50 || type == 0xC2 ? 2 : 1);
}

static void run(struct Psx* p, struct Cheat* c) {
	for (int i = 0; i < c->count; i = next(c, i)) {
		uint32_t a = c->codes[i].address & 0xFFFFFF;
		uint16_t v = c->codes[i].value;
		bool test = true;
		switch (c->codes[i].address >> 24) {
		case 0x30: write8(p, a, v); break;
		case 0x80: write16(p, a, v); break;
		case 0x10: write16(p, a, read16(p, a) + v); break;
		case 0x11: write16(p, a, read16(p, a) - v); break;
		case 0x20: write8(p, a, read8(p, a) + v); break;
		case 0x21: write8(p, a, read8(p, a) - v); break;
		case 0xD0: test = read16(p, a) == v; break;
		case 0xD1: test = read16(p, a) != v; break;
		case 0xD2: test = read16(p, a) < v; break;
		case 0xD3: test = read16(p, a) > v; break;
		case 0xE0: test = read8(p, a) == (v & 0xFF); break;
		case 0xE1: test = read8(p, a) != (v & 0xFF); break;
		case 0xE2: test = read8(p, a) < (v & 0xFF); break;
		case 0xE3: test = read8(p, a) > (v & 0xFF); break;
		case 0xC0:
			if (!c->armed && read16(p, a) != v) return;
			c->armed = true;
			break;
		case 0x50:
			// 5000ccss vvvv, then a 30 or 80 code: c writes, the address going up by s and the value by v
			if (i + 1 < c->count) {
				const struct Code* w = &c->codes[i + 1];
				uint32_t at = w->address & 0xFFFFFF;
				uint16_t value = w->value;
				for (uint32_t k = 0; k < (a >> 8 & 0xFF); k++, at += a & 0xFF, value += v) {
					if (w->address >> 24 == 0x30) write8(p, at, value);
					else if (w->address >> 24 == 0x80) write16(p, at, value);
				}
			}
			break;
		case 0xC2:
			// C2ssssss nnnn, then 80dddddd 0000: n bytes copied from s to d
			if (i + 1 < c->count) {
				uint32_t to = c->codes[i + 1].address & 0xFFFFFF;
				for (uint32_t k = 0; k < v; k++) write8(p, to + k, read8(p, a + k));
			}
			break;
		}
		// A test that fails skips the code after it
		if (!test && i + 1 < c->count) i = next(c, i);
	}
}

void cheatApply(struct Psx* p) {
	for (unsigned i = 0; i < cheatCount; i++) {
		if (cheats[i].enabled) run(p, &cheats[i]);
	}
}

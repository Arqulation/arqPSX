/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/motion.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "arcade/line.h"
#include "psx.h"

enum { BYTE_TIME = CPU_HZ / 3840 };  // 38400 baud, 10 bits to a byte
enum { EVERY = CPU_HZ / 500 };       // between two reports
enum { ZONES = 10 };

struct Motion {
	uint64_t beams;
	struct Line line;
	int64_t reportAt, heardAt;
	uint8_t heard[16];                   // what the game has sent of a question
	uint8_t heardSize;
	bool reporting;
};

struct Motion* motionCreate(void) {
	struct Motion* const m = calloc(1, sizeof *m);
	if (m) motionReset(m);
	return m;
}

void motionFree(struct Motion* m) {
	free(m);
}

void motionReset(struct Motion* m) {
	lineReset(&m->line, BYTE_TIME);
	m->reportAt = m->heardAt = 0;
	m->heardSize = 0;
	m->reporting = false;
}

void motionZones(struct Motion* m, uint32_t zones) {
	static const int8_t beams[ZONES][7] = {
		{ 0, 1, -1 }, { 2, 3, -1 }, { 4, 21, 22, 8, -1 }, { 9, 10, 11, 5, -1 }, { 6, 30, 16, 17, -1 }, { 18, 19, 20, 12, -1 },
		{ 34, 33, 32, 46, -1 }, { 45, 44, 43, 42, 41, 40, 13 }, { 29, 28, 27, 26, -1 }, { 25, 24, 38, 37, 36, 35, 14 },
	};
	m->beams = 0;
	for (int i = 0; i < ZONES; i++) {
		if (zones >> i & 1) for (int k = 0; k < 7 && beams[i][k] >= 0; k++) m->beams |= UINT64_C(1) << beams[i][k];
	}
}

static void say(struct Psx* p, struct Motion* m, const uint8_t* b, int n) {
	for (int i = 0; i < n; i++) linePut(p, &m->line, b[i]);
}

// Questions are AA AA, the unit's number (0 for whichever has none yet), which, how many bytes more, those and
// the sum of all but the first. They come back as they went, as on a ring, and the answer after
static void asked(struct Psx* p, struct Motion* m) {
	uint8_t* const q = m->heard;
	int const n = m->heardSize;
	if (q[1] == 0) {  // (go on)
		say(p, m, q, n);
		m->reporting = true;
		m->reportAt = p->cycles + EVERY;
		return;
	}
	if (q[2] == 0 && q[3] == 1) {  // (take a number: the next free one goes on round)
		q[5]++;
		q[6]++;
	}
	say(p, m, q, n);
	if (!q[2] || q[2] == 0xAA) return;
	uint8_t a[16] = { 0xAA, 0xA5, q[2], q[3] };
	int size;
	if (q[3] == 2) {  // what it is: type 0301, version 1.0.0
		static const uint8_t is[10] = { 0, 0, 3, 1, 0, 1, 0, 0 };
		a[4] = 5;
		memcpy(a + 5, is, sizeof is);
		size = 15;
	} else {
		a[4] = 1;
		size = 6;
	}
	for (int i = 1; i < size; i++) a[size] = (uint8_t) (a[size] + a[i]);
	say(p, m, a, size + 1);
}

static void heard(struct Psx* p, struct Motion* m, uint8_t v) {
	if (p->cycles - m->heardAt > 20 * (int64_t) BYTE_TIME) m->heardSize = 0;
	m->heardAt = p->cycles;
	m->reporting = false;
	if (!m->heardSize && v != 0xAA) return;
	uint8_t* const q = m->heard;
	q[m->heardSize++] = v;
	int const n = m->heardSize;
	int whole = 6;
	if (n > 1 && q[1] == 0xAA) {
		if (n < 4) return;
		if (q[2] == 0xAA || (!q[2] && !q[3])) whole = 4;
		else if (n < 5) return;
		else whole = 6 + q[4];
	}
	if (whole > (int) sizeof m->heard) m->heardSize = 0;
	else if (n >= whole) {
		asked(p, m);
		m->heardSize = 0;
	}
}

void motionRun(struct Psx* p, struct Motion* m) {
	if (m->reporting && p->cycles >= m->reportAt) {
		m->reportAt += EVERY;
		if (m->reportAt <= p->cycles) m->reportAt = p->cycles + EVERY;
		if (!lineWaiting(&m->line)) {
			uint8_t b[7] = { 0 };
			for (int i = 0; i < 6; i++) {
				b[i] = m->beams >> i * 8 & 0x7F;
				if (!i) b[i] |= 0x80;
				b[6] = (b[6] + b[i]) & 0x7F;
			}
			say(p, m, b, 7);
		}
	}
	lineRun(p, &m->line);
	if (m->reporting) psxSchedule(p, m->reportAt);
}

uint16_t motionLineRead(struct Psx* p, struct Motion* m, unsigned reg) {
	motionRun(p, m);
	return lineRead(p, &m->line, reg);
}

void motionLineWrite(struct Psx* p, struct Motion* m, unsigned reg, uint16_t v) {
	motionRun(p, m);
	if (!reg) heard(p, m, (uint8_t) v);
	lineWrite(p, &m->line, reg, v);
	motionRun(p, m);
}

void motionState(struct Psx* p, struct Motion* m, struct SaveState* s) {
	stateBytes(s, &m->line, sizeof *m - offsetof(struct Motion, line));
	if (!s->load || !s->data) return;
	STATE_BOOLS(&m->reporting);
	lineLoaded(p, &m->line, BYTE_TIME);
	m->reportAt = stateClamp(m->reportAt, 0, p->cycles + EVERY);
	m->heardAt = stateClamp(m->heardAt, 0, p->cycles);
	if (m->heardSize >= sizeof m->heard) m->heardSize = 0;
}

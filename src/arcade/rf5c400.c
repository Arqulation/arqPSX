/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/rf5c400.h"

#include <math.h>
#include <string.h>

// What its registers do, and the volumes' and envelopes' curves, are as MAME found them (sound/rf5c400.cpp); the envelopes'
// speeds are a guess there too. Its effects (reverb, chorus) aren't known, and are left out.

enum { OFF, ATTACK, DECAY, RELEASE };
enum { START_HIGH, START_LOW, PITCH, END_LOW, END_LOOP_HIGH, LOOP_LOW, PAN, EFFECT, VOLUME, ATTACK_RATE, DECAY_RATE = 12, RELEASE_RATE = 14 };
#define FULL (1 << 30)
enum { PAN_MOST = 0x47 };

static int32_t loudness[256], pans[256];  // 255 and 32768 are all of it

static void tables(void) {
	if (loudness[0]) return;
	double v = 255;
	for (int i = 0; i < 256; i++) {
		pans[i] = i <= PAN_MOST ? (int32_t) (sqrt((double) (PAN_MOST - i) / PAN_MOST) * 32768 + 0.5) : 0;
		loudness[i] = (int32_t) v;
		v *= 0.96813851990269;  // (4.5 dB for every 16)
	}
}

static uint32_t startOf(const struct RfVoice* v) {
	return (uint32_t) (v->reg[START_HIGH] & 0xFF00) << 8 | v->reg[START_LOW];
}

// A rate register's speed: all of the way in `samples` at `fast` or less, and none at `slow`
static int32_t speed(uint16_t reg, int fast, int slow, int32_t samples) {
	int rate = reg >> 8;
	if (rate & 0x80) rate = (rate & 0x7F) + 0x1F;
	if (rate >= slow) return 0;
	return rate < fast ? FULL / samples : (int32_t) ((int64_t) (FULL / samples) * (slow - rate) / (slow - fast));
}

void rf5c400Power(struct Rf5c400* c) {
	tables();
	memset(c, 0, sizeof *c);
}
void rf5c400Loaded(struct Rf5c400* c) {
	tables();
	c->asked &= 31;
	for (int i = 0; i < 32; i++) {
		struct RfVoice* v = &c->voices[i];
		if (v->stage > RELEASE) v->stage = OFF;
		if (v->level < 0 || v->level > FULL) v->level = 0;
		if (v->step > FULL || v->step < -FULL) v->step = 0;
		v->at &= 0xFFFFFFFFFFull;
	}
}

uint16_t rf5c400Read(struct Rf5c400* c, const uint16_t* memory, unsigned reg) {
	switch (reg) {
	case 0x00: return c->control;
	case 0x09: {
		const struct RfVoice* v = &c->voices[c->asked];
		return v->stage == OFF ? 0 : (uint16_t) (((uint32_t) (v->at >> 16) - startOf(v)) >> 6);
	}
	case 0x13: return memory[c->address & (RF5C400_WORDS - 1)];
	}
	return 0;
}

static void key(struct RfVoice* v, int how) {
	if (how == 3) {
		v->at = (uint64_t) startOf(v) << 16;
		v->stage = ATTACK;
		v->level = 0;
		v->step = v->reg[ATTACK_RATE] >> 8 < 2 ? FULL : speed(v->reg[ATTACK_RATE], 2, 0x80, 4410);
	} else if (how == 2) {
		if (v->stage == OFF) return;
		v->stage = RELEASE;
		v->step = v->reg[RELEASE_RATE] & 0x80 ? 0 : -speed(v->reg[RELEASE_RATE], 0x20, 0x54, 6174);
	} else {
		v->stage = OFF;
		v->level = v->step = 0;
	}
}

void rf5c400Write(struct Rf5c400* c, uint16_t* memory, unsigned reg, uint16_t v) {
	if (reg >= 0x400) {
		c->voices[reg >> 5 & 31].reg[reg & 31] = v;
		return;
	}
	switch (reg) {
	case 0x00: c->control = v; break;
	case 0x01: key(&c->voices[v & 31], v >> 5 & 3); break;
	case 0x08: c->asked = v & 31; break;
	case 0x09: case 0x11: c->address = (c->address & ~0xFFFFu) | v; break;
	case 0x12: c->address = (c->address & 0xFFFF) | (uint32_t) v << 16; break;
	case 0x13: c->data = v; break;
	case 0x14:
		if ((v & 3) == 3) memory[c->address & (RF5C400_WORDS - 1)] = c->data;
		break;
	}
}

static void envelope(struct RfVoice* v) {
	v->level += v->step;  // (neither is ever more than 1 << 30, and one of them is 0 or less but in the attack)
	if (v->stage == ATTACK) {
		if (v->level < FULL && v->level >= 0) return;
		v->level = FULL;
		v->stage = DECAY;
		uint16_t const rate = v->reg[DECAY_RATE];
		v->step = rate & 0x80 || rate == 0x100 ? 0 : -speed(rate, 0x20, 0x73, 17640);
	} else if (v->level <= 0) {
		v->stage = OFF;
		v->level = v->step = 0;
	}
}

void rf5c400Sample(struct Rf5c400* c, const uint16_t* memory, int32_t out[2]) {
	out[0] = out[1] = 0;
	for (int i = 0; i < 32; i++) {
		struct RfVoice* v = &c->voices[i];
		if (v->stage == OFF) continue;
		uint32_t const start = startOf(v), end = (uint32_t) (v->reg[END_LOOP_HIGH] & 0xFF) << 16 | v->reg[END_LOW];
		if (start == end) continue;
		uint16_t raw = memory[(v->at >> 16) & (RF5C400_WORDS - 1)];
		int const kind = v->reg[VOLUME] >> 14 & 3;
		if (kind == 3) raw = 0;
		else if (kind == 1) raw = (uint16_t) (raw << 8);
		else if (kind == 2) raw &= 0xFF00;
		// (a sign and how much, not two's complement)
		int32_t s = raw & 0x8000 ? (int16_t) (raw ^ 0x7FFF) : raw;
		envelope(v);
		s = (int32_t) ((int64_t) (s * loudness[v->reg[VOLUME] & 0xFF] >> 9) * v->level >> 30);
		out[0] += s * pans[v->reg[PAN] & 0xFF] >> 15;
		out[1] += s * pans[v->reg[PAN] >> 8] >> 15;
		v->at += (uint64_t) ((uint32_t) (v->reg[PITCH] & 0x1FFF) << (v->reg[PITCH] >> 13)) * 4;
		if ((v->at >> 16) > end) {
			// (a loop longer than the sound itself starts it over: a stream's buffer, filled as it plays)
			uint64_t const loop = (uint64_t) ((uint32_t) (v->reg[END_LOOP_HIGH] & 0xFF00) << 8 | v->reg[LOOP_LOW]) << 16;
			v->at = v->at < loop ? 0 : v->at - loop;
			if (v->at < (uint64_t) start << 16) v->at = (uint64_t) start << 16;
		}
	}
}

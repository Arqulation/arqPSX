/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "namco.h"

#include "psx.h"
#include "files.h"
#include "sets.h"
#include "sys573.h"

#include <stdio.h>
#include <string.h>

enum {
	VOICE_CYCLES = 384,           // to a sample of the C352, which makes 88200 a second
	EEPROM_TIME = CPU_HZ / 5000,  // a byte takes 200 us to write
	KEPT = 128,
};

// --- the sound

static void voiced(struct NamcoVoices* v, int32_t left, int32_t right) {
	if (!v->hasHalf) {
		v->half[0] = left, v->half[1] = right;
		v->hasHalf = true;
		return;
	}
	int16_t* const to = v->ring[v->made++ & (NAMCO_RING - 1)];
	to[0] = (int16_t) ((v->half[0] + left) >> 1), to[1] = (int16_t) ((v->half[1] + right) >> 1);
	v->hasHalf = false;
}

#define C352_NAME(x) boardC352##x
#define C352_TO struct NamcoVoices
#define C352_OUT(to, fl, fr, rl, rr) ((void) (rl), (void) (rr), voiced(to, fl, fr))  // (the rear's outputs aren't fitted)
#include "c352.inc"

void namcoVoicesReset(struct NamcoVoices* v, int64_t now) {
	v->made = v->taken = 0;
	v->half[0] = v->half[1] = 0;
	v->hasHalf = false;
	v->at = now;
	boardC352Power(&v->chip);
}

void namcoVoicesTo(struct NamcoVoices* v, int64_t now) {
	int64_t const n = (now - v->at) / VOICE_CYCLES;
	if (n <= 0) return;
	boardC352To(&v->chip, v->samples, v->size, n, v);
	boardC352Frame(&v->chip, n);
	v->at += n * VOICE_CYCLES;
}

uint16_t namcoVoicesRead(struct NamcoVoices* v, int64_t now, unsigned reg) {
	namcoVoicesTo(v, now);
	return boardC352Read(&v->chip, reg);
}
void namcoVoicesWrite(struct NamcoVoices* v, int64_t now, unsigned reg, uint16_t data, uint16_t mask) {
	namcoVoicesTo(v, now);
	boardC352Write(&v->chip, reg, data, mask);
}

void namcoVoicesMix(struct NamcoVoices* v, int16_t* samples, int n) {
	// (it keeps no more than a few samples behind the SPU's)
	if (v->made - v->taken > (uint32_t) n + 64) v->taken = v->made - (uint32_t) n;
	for (int i = 0; i < n * 2 && v->taken != v->made; i += 2) {
		const int16_t* from = v->ring[v->taken++ & (NAMCO_RING - 1)];
		for (int k = 0; k < 2; k++) {
			int const sum = samples[i + k] + from[k];
			samples[i + k] = (int16_t) (sum > 32767 ? 32767 : sum < -32768 ? -32768 : sum);
		}
	}
}

void namcoVoicesKept(struct NamcoVoices* v, struct SaveState* s) {
	struct { int16_t samples[KEPT][2]; int32_t half[2]; uint32_t count, hasHalf; } left;
	memset(&left, 0, sizeof left);
	left.count = v->made - v->taken < KEPT ? v->made - v->taken : KEPT;
	for (uint32_t i = 0; i < left.count; i++) memcpy(left.samples[i], v->ring[(v->made - left.count + i) & (NAMCO_RING - 1)], 4);
	memcpy(left.half, v->half, sizeof left.half);
	left.hasHalf = v->hasHalf;
	STATE(s, left);
	if (!s->load || !s->data) return;
	v->taken = 0;
	v->made = left.count < KEPT ? left.count : KEPT;
	memcpy(v->ring, left.samples, sizeof left.samples);
	for (int k = 0; k < 2; k++) v->half[k] = (int32_t) stateClamp(left.half[k], -32768, 32767);
	v->hasHalf = left.hasHalf != 0;
}
void namcoVoicesLoaded(struct NamcoVoices* v, int64_t now) {
	boardC352Loaded(&v->chip);
	// (it goes with the sound's processor, which ends its instruction: it can be a little ahead)
	v->at = stateClamp(v->at, now - CPU_HZ, now + CPU_HZ / 60);
}

// --- the settings

uint8_t namcoEepromRead(const struct NamcoEeprom* e, int64_t now, uint32_t at) {
	// (while it writes, the byte's top bit reads the other way)
	return now < e->busy ? e->last ^ 0x80 : e->data[at & (NAMCO_EEPROM - 1)];
}
void namcoEepromWrite(struct NamcoEeprom* e, int64_t now, uint32_t at, uint8_t data) {
	at &= NAMCO_EEPROM - 1;
	if (now < e->busy || e->data[at] == data) return;
	e->data[at] = e->last = data;
	e->busy = now + EEPROM_TIME;
	e->dirty = true;
	e->changedAt = now;
}
void namcoEepromLoaded(struct NamcoEeprom* e, int64_t now) {
	e->busy = stateClamp(e->busy, 0, now + EEPROM_TIME);
}

struct Kept {
	char magic[8], set[16];
	uint8_t eeprom[NAMCO_EEPROM];
};

int64_t namcoEepromDirty(const struct NamcoEeprom* e, int64_t now) {
	return e->dirty ? now - e->changedAt + 1 : 0;
}
bool namcoEepromSave(struct NamcoEeprom* e, const char* magic, const char* path) {
	struct Kept k;
	memset(&k, 0, sizeof k);
	snprintf(k.magic, sizeof k.magic, "%s", magic);
	snprintf(k.set, sizeof k.set, "%s", arcGame.set->name);
	memcpy(k.eeprom, e->data, NAMCO_EEPROM);
	char beside[4096];
	FILE* f = arcFileBegin(path, beside, sizeof beside);
	if (!f || !arcFileFinish(f, fwrite(&k, sizeof k, 1, f) == 1, beside, path)) return false;
	e->dirty = false;
	return true;
}
bool namcoEepromLoad(struct NamcoEeprom* e, const char* magic, const char* path) {
	struct Kept k;
	FILE* f = arqFopen(path, "rb");
	if (!f) return false;
	bool const good = fread(&k, sizeof k, 1, f) == 1 && !strncmp(k.magic, magic, sizeof k.magic) && !strncmp(k.set, arcGame.set->name, sizeof k.set);
	fclose(f);
	if (!good) return false;
	memcpy(e->data, k.eeprom, NAMCO_EEPROM);
	e->dirty = false;
	return true;
}

// --- the controls

static uint32_t heldBit(const struct ArcField* f) {
	static const uint32_t buttons[6] = { SYS573_BUTTON1, SYS573_BUTTON2, SYS573_BUTTON3, SYS573_BUTTON4, SYS573_BUTTON5, SYS573_BUTTON6 };
	switch (f->kind) {
	case ARC_FIELD_UP: return SYS573_UP;
	case ARC_FIELD_DOWN: return SYS573_DOWN;
	case ARC_FIELD_LEFT: return SYS573_LEFT;
	case ARC_FIELD_RIGHT: return SYS573_RIGHT;
	case ARC_FIELD_BUTTON: return f->number >= 1 && f->number <= 6 ? buttons[f->number - 1] : 0;
	case ARC_FIELD_START: return SYS573_START;
	case ARC_FIELD_COIN: return SYS573_COIN;
	case ARC_FIELD_SERVICE: return SYS573_SERVICE;
	case ARC_FIELD_TEST: return SYS573_TEST;
	}
	return 0;
}

uint32_t namcoPort(const char* tag, uint32_t rest, const uint32_t held[4], uint32_t analog) {
	const struct ArcInputList* list = &arcInputs[arcGame.set->inputs];
	uint32_t v = rest;
	for (int i = list->first; i < list->first + list->count; i++) {
		if (strcmp(arcStrings[arcPorts[i].tag], tag)) continue;
		for (int k = arcPorts[i].first; k < arcPorts[i].first + arcPorts[i].count; k++) {
			const struct ArcField* f = &arcFields[k];
			uint32_t at = f->value;
			if (f->kind == ARC_FIELD_PADDLE || f->kind == ARC_FIELD_TRIGGER || f->kind == ARC_FIELD_PEDAL || f->kind == ARC_FIELD_BRAKE) at = analog;
			else if (f->player < 4 && held[f->player] & heldBit(f)) at ^= f->mask;
			v = (v & ~f->mask) | (at & f->mask);
		}
	}
	return v;
}

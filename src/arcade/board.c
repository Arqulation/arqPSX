/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/board.h"

#include "arcade/namcos11.h"
#include "arcade/sets.h"
#include "arcade/sys573.h"
#include "psx.h"

#include <stdio.h>

bool boardStart(struct Psx* p, char* problem, size_t size) {
	switch (arcGame.set->board) {
	case ARC_BOARD_SYS573: return sys573Start(p, problem, size);
	case ARC_BOARD_NAMCOS11: return sys11Start(p, problem, size);
	}
	snprintf(problem, size, "its board isn't emulated");
	return false;
}

void boardStop(struct Psx* p) {
	sys573Stop(p);
	sys11Stop(p);
}
void boardReset(struct Psx* p) {
	if (p->sys11) sys11Reset(p); else sys573Reset(p);
}
void boardState(struct Psx* p, struct SaveState* s) {
	if (p->sys11) sys11State(p, s); else sys573State(p, s);
}
void boardRun(struct Psx* p) {
	if (p->sys11) sys11Run(p); else sys573Run(p);
}
uint16_t boardIn(struct Psx* p, uint32_t a) {
	return p->sys11 ? sys11Read(p, a) : sys573Read(p, a);
}
void boardOut(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask) {
	if (p->sys11) sys11Write(p, a, v, mask); else sys573Write(p, a, v, mask);
}
void boardAudio(struct Psx* p, int16_t* samples, int n) {
	if (p->sys11) sys11Audio(p, samples, n); else sys573Audio(p, samples, n);
}
void boardInput(struct Psx* p, int player, uint32_t held) {
	if (p->sys11) sys11Input(p, player, held); else sys573Input(p, player, held);
}
void boardAnalog(struct Psx* p, int channel, uint8_t value) {
	if (p->sys11) sys11Analog(p, channel, value); else sys573Analog(p, channel, value);
}
bool boardDisc(struct Psx* p, int n) {
	return p->sys573 && sys573Disc(p, n);
}
int boardDiscAt(const struct Psx* p) {
	return p->sys573 ? sys573DiscAt(p) : -1;
}
bool boardCards(const struct Psx* p) {
	return p->sys573 && sys573Cards(p);
}
int64_t boardSettingsDirty(const struct Psx* p) {
	return p->sys11 ? sys11SettingsDirty(p) : sys573SettingsDirty(p);
}
bool boardSaveSettings(struct Psx* p, const char* path) {
	return p->sys11 ? sys11SaveSettings(p, path) : sys573SaveSettings(p, path);
}
bool boardLoadSettings(struct Psx* p, const char* path) {
	return p->sys11 ? sys11LoadSettings(p, path) : sys573LoadSettings(p, path);
}
int64_t boardFlashDirty(const struct Psx* p) {
	return p->sys573 ? sys573FlashDirty(p) : 0;
}
bool boardSaveFlash(struct Psx* p, const char* path) {
	return p->sys573 && sys573SaveFlash(p, path);
}
bool boardLoadFlash(struct Psx* p, const char* path) {
	return p->sys573 && sys573LoadFlash(p, path);
}

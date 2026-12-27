/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/board.h"

#include "arcade/gq.h"
#include "arcade/gv.h"
#include "arcade/namcos10.h"
#include "arcade/namcos11.h"
#include "arcade/namcos12.h"
#include "arcade/sets.h"
#include "arcade/sys573.h"
#include "arcade/twinkle.h"
#include "arcade/zn.h"
#include "psx.h"

#include <stdio.h>

bool boardStart(struct Psx* p, char* problem, size_t size) {
	switch (arcGame.set->board) {
	case ARC_BOARD_SYS573: return sys573Start(p, problem, size);
	case ARC_BOARD_NAMCOS10: return sys10Start(p, problem, size);
	case ARC_BOARD_NAMCOS11: return sys11Start(p, problem, size);
	case ARC_BOARD_NAMCOS12: return sys12Start(p, problem, size);
	case ARC_BOARD_ZN: return znStart(p, problem, size);
	case ARC_BOARD_KONAMIGQ: return gqStart(p, problem, size);
	case ARC_BOARD_KONAMIGV: return gvStart(p, problem, size);
	case ARC_BOARD_TWINKLE: return twinkleStart(p, problem, size);
	}
	snprintf(problem, size, "its board isn't emulated");
	return false;
}

void boardStop(struct Psx* p) {
	sys573Stop(p);
	sys11Stop(p);
	sys12Stop(p);
	znStop(p);
	twinkleStop(p);
	gvStop(p);
	gqStop(p);
	sys10Stop(p);
}
void boardReset(struct Psx* p) {
	if (p->sys10) sys10Reset(p); else if (p->gq) gqReset(p); else if (p->gv) gvReset(p); else if (p->twinkle) twinkleReset(p); else if (p->zn) znReset(p); else if (p->sys12) sys12Reset(p); else if (p->sys11) sys11Reset(p); else sys573Reset(p);
}
void boardState(struct Psx* p, struct SaveState* s) {
	if (p->sys10) sys10State(p, s); else if (p->gq) gqState(p, s); else if (p->gv) gvState(p, s); else if (p->twinkle) twinkleState(p, s); else if (p->zn) znState(p, s); else if (p->sys12) sys12State(p, s); else if (p->sys11) sys11State(p, s); else sys573State(p, s);
}
bool boardExpired(const struct Psx* p) {
	return p->sys10 ? sys10Expired(p) : p->twinkle ? twinkleExpired(p) : p->zn && znExpired(p);
}
void boardRun(struct Psx* p) {
	if (p->sys10) sys10Run(p); else if (p->gq) gqRun(p); else if (p->gv) gvRun(p); else if (p->twinkle) twinkleRun(p); else if (p->zn) znRun(p); else if (p->sys12) sys12Run(p); else if (p->sys11) sys11Run(p); else sys573Run(p);
}
void boardVblank(struct Psx* p, bool in) {
	if (p->sys12) sys12Vblank(p, in); else if (p->zn) znVblank(p, in);
}
void boardClock(struct Psx* p, int64_t now) {
	if (p->twinkle) twinkleClock(p, now); else if (p->sys12) sys12Clock(p, now); else if (p->sys573) sys573Clock(p, now);
}
uint16_t boardIn(struct Psx* p, uint32_t a) {
	return p->sys10 ? sys10Read(p, a) : p->gq ? gqRead(p, a) : p->gv ? gvRead(p, a) : p->twinkle ? twinkleRead(p, a) : p->zn ? znRead(p, a) : p->sys12 ? sys12Read(p, a) : p->sys11 ? sys11Read(p, a) : sys573Read(p, a);
}
void boardOut(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask) {
	if (p->sys10) sys10Write(p, a, v, mask); else if (p->gq) gqWrite(p, a, v, mask); else if (p->gv) gvWrite(p, a, v, mask); else if (p->twinkle) twinkleWrite(p, a, v, mask); else if (p->zn) znWrite(p, a, v, mask); else if (p->sys12) sys12Write(p, a, v, mask); else if (p->sys11) sys11Write(p, a, v, mask); else sys573Write(p, a, v, mask);
}
void boardAudio(struct Psx* p, int16_t* samples, int n) {
	if (p->sys10) sys10Audio(p, samples, n); else if (p->gq) gqAudio(p, samples, n); else if (p->gv) gvAudio(p, samples, n); else if (p->twinkle) twinkleAudio(p, samples, n); else if (p->zn) znAudio(p, samples, n); else if (p->sys12) sys12Audio(p, samples, n); else if (p->sys11) sys11Audio(p, samples, n); else sys573Audio(p, samples, n);
}
void boardInput(struct Psx* p, int player, uint32_t held) {
	if (p->sys10) sys10Input(p, player, held); else if (p->gq) gqInput(p, player, held); else if (p->gv) gvInput(p, player, held); else if (p->twinkle) twinkleInput(p, player, held); else if (p->zn) znInput(p, player, held); else if (p->sys12) sys12Input(p, player, held); else if (p->sys11) sys11Input(p, player, held); else sys573Input(p, player, held);
}
void boardAnalog(struct Psx* p, int channel, uint16_t value) {
	if (p->sys10) sys10Analog(p, channel, value); else if (p->gv) gvAnalog(p, channel, (uint8_t) value); else if (p->zn) znAnalog(p, channel, (uint8_t) value);
	else if (p->sys12) sys12Analog(p, channel, value);
	else if (p->sys11) sys11Analog(p, channel, (uint8_t) value);
	else if (p->sys573) sys573Analog(p, channel, (uint8_t) value);
}
bool boardHasGuns(const struct Psx* p) {
	return p->gq ? true : p->sys10 ? sys10HasGuns(p) : p->gv ? gvHasGuns(p) : p->zn ? znHasGuns(p) : p->sys12 ? sys12HasGuns(p) : p->sys11 && sys11HasGuns(p);
}
void boardGun(struct Psx* p, int player, float x, float y) {
	if (p->sys10) sys10Gun(p, player, x, y); else if (p->gq) gqGun(p, player, x, y); else if (p->gv) gvGun(p, player, x, y); else if (p->zn) znGun(p, player, x, y); else if (p->sys12) sys12Gun(p, player, x, y); else if (p->sys11) sys11Gun(p, player, x, y);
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
	return p->sys10 ? sys10SettingsDirty(p) : p->gq ? gqSettingsDirty(p) : p->gv ? gvSettingsDirty(p) : p->twinkle ? twinkleSettingsDirty(p) : p->zn ? znSettingsDirty(p) : p->sys12 ? sys12SettingsDirty(p) : p->sys11 ? sys11SettingsDirty(p) : sys573SettingsDirty(p);
}
bool boardSaveSettings(struct Psx* p, const char* path) {
	return p->sys10 ? sys10SaveSettings(p, path) : p->gq ? gqSaveSettings(p, path) : p->gv ? gvSaveSettings(p, path) : p->twinkle ? twinkleSaveSettings(p, path) : p->zn ? znSaveSettings(p, path) : p->sys12 ? sys12SaveSettings(p, path) : p->sys11 ? sys11SaveSettings(p, path) : sys573SaveSettings(p, path);
}
bool boardLoadSettings(struct Psx* p, const char* path) {
	return p->sys10 ? sys10LoadSettings(p, path) : p->gq ? gqLoadSettings(p, path) : p->gv ? gvLoadSettings(p, path) : p->twinkle ? twinkleLoadSettings(p, path) : p->zn ? znLoadSettings(p, path) : p->sys12 ? sys12LoadSettings(p, path) : p->sys11 ? sys11LoadSettings(p, path) : sys573LoadSettings(p, path);
}
int64_t boardFlashDirty(const struct Psx* p) {
	return p->gq ? gqFlashDirty(p) : p->gv ? gvFlashDirty(p) : p->sys573 ? sys573FlashDirty(p) : p->zn ? znFlashDirty(p) : 0;
}
bool boardSaveFlash(struct Psx* p, const char* path) {
	return p->gq ? gqSaveFlash(p, path) : p->gv ? gvSaveFlash(p, path) : p->zn ? znSaveFlash(p, path) : p->sys573 && sys573SaveFlash(p, path);
}
bool boardLoadFlash(struct Psx* p, const char* path) {
	return p->gq ? gqLoadFlash(p, path) : p->gv ? gvLoadFlash(p, path) : p->zn ? znLoadFlash(p, path) : p->sys573 && sys573LoadFlash(p, path);
}

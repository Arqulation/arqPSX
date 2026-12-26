/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_BOARD_H
#define ARC_BOARD_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct Psx;
struct SaveState;

// The arcade board around the machine, whichever it is: what follows goes on to its own file. Only for a machine that
// has one (Psx's board), but for boardStart.

// Puts the loaded game (arcGame) on its board. False with the reason in problem
bool boardStart(struct Psx* p, char* problem, size_t size);
void boardStop(struct Psx* p);
void boardReset(struct Psx* p);
void boardState(struct Psx* p, struct SaveState* s);
// What's due by now
void boardRun(struct Psx* p);
// Whether its watchdog has gone hungry, which resets the machine
bool boardExpired(const struct Psx* p);
// The picture ends, or the next one starts; and the time for its clock, if it has one: seconds since 1970, as they'd be here
void boardVblank(struct Psx* p, bool in);
void boardClock(struct Psx* p, int64_t now);
// The expansion bus: 16 bits wide, `a` even
uint16_t boardIn(struct Psx* p, uint32_t a);
void boardOut(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask);
// Adds the board's own sound to n samples
void boardAudio(struct Psx* p, int16_t* samples, int n);
// Player n's (0 to 3) lever and buttons held (the bits are in sys573.h), and a wheel, pedal or stick
void boardInput(struct Psx* p, int player, uint32_t held);
void boardAnalog(struct Psx* p, int channel, uint16_t value);
// Whether it has light guns, and where player n's (0 or 1) points, from 0 to 1 across and down the picture
bool boardHasGuns(const struct Psx* p);
void boardGun(struct Psx* p, int player, float x, float y);
// Its discs, if it has any (as in sys573.h)
bool boardDisc(struct Psx* p, int n);
int boardDiscAt(const struct Psx* p);
bool boardCards(const struct Psx* p);
// What it keeps when it's off (as in sys573.h): the settings, and what's installed
int64_t boardSettingsDirty(const struct Psx* p);
bool boardSaveSettings(struct Psx* p, const char* path);
bool boardLoadSettings(struct Psx* p, const char* path);
int64_t boardFlashDirty(const struct Psx* p);
bool boardSaveFlash(struct Psx* p, const char* path);
bool boardLoadFlash(struct Psx* p, const char* path);

#endif

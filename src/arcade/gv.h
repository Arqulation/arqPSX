/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_GV_H
#define ARC_GV_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct Psx;
struct SaveState;

// Konami's GV: a console's own memories with a SCSI CD-ROM drive and an EEPROM; some games add flash, trackballs, light
// guns or sensors for a player's pulse and sweat. The calls are as board.h has them
bool gvStart(struct Psx* p, char* problem, size_t size);
void gvStop(struct Psx* p);
void gvReset(struct Psx* p);
void gvState(struct Psx* p, struct SaveState* s);
void gvRun(struct Psx* p);
uint16_t gvRead(struct Psx* p, uint32_t a);
void gvWrite(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask);
void gvAudio(struct Psx* p, int16_t* samples, int n);
void gvInput(struct Psx* p, int player, uint32_t held);
void gvDmaPump(struct Psx* p);
// Player n's (0 or 1) trackball rolled by so much
void gvRoll(struct Psx* p, int player, int x, int y);
// The sensors: 0 the pulse in beats a minute (0 for no hand there), 1 the sweat, up to 128
void gvAnalog(struct Psx* p, int channel, uint8_t value);
bool gvHasGuns(const struct Psx* p);
void gvGun(struct Psx* p, int player, float x, float y);
int64_t gvSettingsDirty(const struct Psx* p);
bool gvSaveSettings(struct Psx* p, const char* path);
bool gvLoadSettings(struct Psx* p, const char* path);
int64_t gvFlashDirty(const struct Psx* p);
bool gvSaveFlash(struct Psx* p, const char* path);
bool gvLoadFlash(struct Psx* p, const char* path);

#endif

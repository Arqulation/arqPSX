/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_GQ_H
#define ARC_GQ_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct Psx;
struct SaveState;

// Konami's GQ: a PlayStation with twice the memories, a SCSI hard disk, an EEPROM, three light guns and a sound board of its own.
// The calls are as board.h has them
bool gqStart(struct Psx* p, char* problem, size_t size);
void gqStop(struct Psx* p);
void gqReset(struct Psx* p);
void gqState(struct Psx* p, struct SaveState* s);
void gqRun(struct Psx* p);
uint16_t gqRead(struct Psx* p, uint32_t a);
void gqWrite(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask);
void gqAudio(struct Psx* p, int16_t* samples, int n);
void gqInput(struct Psx* p, int player, uint32_t held);
void gqDmaPump(struct Psx* p);
void gqGun(struct Psx* p, int player, float x, float y);
int64_t gqSettingsDirty(const struct Psx* p);
bool gqSaveSettings(struct Psx* p, const char* path);
bool gqLoadSettings(struct Psx* p, const char* path);
// What's been written to the hard disk
int64_t gqFlashDirty(const struct Psx* p);
bool gqSaveFlash(struct Psx* p, const char* path);
bool gqLoadFlash(struct Psx* p, const char* path);

#endif

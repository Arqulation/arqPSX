/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_ZN_H
#define ARC_ZN_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct Psx;
struct SaveState;

// Sony's ZN boards, which many makers put their own ROM boards on. The serial port, where a console has its
// controllers, has a security chip on the main board and another on the game's, which answer what they're sent by a
// key of 8 bytes each (in the sets), and a small processor that reads the switches and the wheels.
bool znStart(struct Psx* p, char* problem, size_t size);
void znStop(struct Psx* p);
void znReset(struct Psx* p);
void znState(struct Psx* p, struct SaveState* s);
uint16_t znRead(struct Psx* p, uint32_t a);
void znWrite(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask);
// A byte on the serial port: what comes back in out, and cycles until the processor asks for the next (0: it doesn't)
int znSerial(struct Psx* p, uint8_t in, uint8_t* out);
// The ROM board's own sound
void znRun(struct Psx* p);
bool znExpired(const struct Psx* p);
void znAudio(struct Psx* p, int16_t* samples, int n);
// A DMA from its disk, if it has one; its light guns, whose turn it is changing with each frame, and what the GPU says one saw
bool znDmaRead(struct Psx* p, uint32_t address, uint32_t words);
// A lever or wheel (1 and 2, at 0 to FF), or a handle (3 and 4: how fast it turns, 80 not at all)
void znAnalog(struct Psx* p, int channel, uint8_t value);
// A mahjong panel's keys, a bit for each of enum ArcKey, for a cabinet that has one; and the place of a pad's cursor on it
struct ZnPanel {
	uint32_t keys;
	uint8_t key, moves;
};
struct ZnPanel* znPanel(struct Psx* p);
bool znHasGuns(const struct Psx* p);
void znGun(struct Psx* p, int player, float x, float y);
void znVblank(struct Psx* p, bool in);
uint32_t znSeen(const struct Psx* p);
void znUnseen(struct Psx* p);
void znInput(struct Psx* p, int player, uint32_t held);
int64_t znSettingsDirty(const struct Psx* p);
bool znSaveSettings(struct Psx* p, const char* path);
bool znLoadSettings(struct Psx* p, const char* path);
int64_t znFlashDirty(const struct Psx* p);  // (a G-NET's flash chips)
bool znSaveFlash(struct Psx* p, const char* path);
bool znLoadFlash(struct Psx* p, const char* path);
bool znBlank(const struct Psx* p);

// How long the processor's DSR line stays down (5 us)
enum { ZN_DSR = 169 };

#endif

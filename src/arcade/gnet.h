/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_GNET_H
#define ARC_GNET_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

struct Gnet;
struct SaveState;
struct ZnZoom;

// Taito's G-NET on a ZN board: flash chips for the program and the sounds, which the BIOS fills from a PC Card that
// answers only to its password. The times are the PlayStation's CPU's cycles.
struct Gnet* gnetCreate(const char* card, int64_t now, bool exact, char* problem, size_t size);
void gnetDestroy(struct Gnet* g);
void gnetReset(struct Gnet* g, int64_t now);
bool gnetOurs(uint32_t a);
uint16_t gnetRead(struct Gnet* g, int64_t now, uint32_t a, unsigned lanes);
void gnetWrite(struct Gnet* g, int64_t now, uint32_t a, uint16_t v, uint16_t mask);
struct ZnZoom* gnetZoom(struct Gnet* g, int64_t now);  // the sound board, which runs from two of the chips
void gnetReadable(struct Gnet* g);                     // puts the sound's chips back to reading, as its reset does
bool gnetWritten(const struct Gnet* g, int64_t now);  // whether its EPROM has written the BIOS, and it is to start again
bool gnetBlank(const struct Gnet* g);                  // whether the card was never copied
void gnetState(struct Gnet* g, struct SaveState* s, int64_t now);
// The chips' file, and what the game wrote to its card
int64_t gnetFlashDirty(const struct Gnet* g, int64_t now);
bool gnetSaveFlash(struct Gnet* g, const char* path);
bool gnetLoadFlash(struct Gnet* g, const char* path);
int64_t gnetCardDirty(const struct Gnet* g, int64_t now);
bool gnetSaveCard(struct Gnet* g, FILE* f);
bool gnetLoadCard(struct Gnet* g, FILE* f);

#endif

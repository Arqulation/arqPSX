/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_ZNDISK_H
#define ARC_ZNDISK_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

struct SaveState;
struct ZnDisk;

// The hard disk on Acclaim's and Atari's ROM boards, on interrupt 10, with VIA's VT83C461 before it on Atari's. The
// times are in the CPU's cycles.
struct ZnDisk* zndCreate(const char* path, int64_t now, bool atari, char* problem, size_t size);
void zndDestroy(struct ZnDisk* d);
void zndReset(struct ZnDisk* d, int64_t now);
int64_t zndRun(struct ZnDisk* d, int64_t now);  // when it has something to do next, INT64_MAX for never
bool zndIrq(const struct ZnDisk* d);
uint32_t zndRises(const struct ZnDisk* d);  // how often it has gone up, which it can do again within one access
bool zndOurs(const struct ZnDisk* d, uint32_t a);
uint16_t zndRead(struct ZnDisk* d, int64_t now, uint32_t a, unsigned lanes);  // lanes: which bytes of the 16 bits are read
void zndWrite(struct ZnDisk* d, int64_t now, uint32_t a, uint16_t v, uint16_t mask);
uint16_t zndWord(struct ZnDisk* d, int64_t now);  // for a DMA
void zndState(struct ZnDisk* d, struct SaveState* s, int64_t now);
// What the game has written to it, which isn't put in the disk's file
int64_t zndDirty(const struct ZnDisk* d, int64_t now);
bool zndSave(struct ZnDisk* d, FILE* f);
bool zndLoad(struct ZnDisk* d, FILE* f);

#endif

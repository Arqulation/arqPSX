/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_FILES_H
#define ARC_FILES_H
#include "arcade/sets.h"
#include "inplace.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// A board's saved file: written beside and then put in place, so that one that's cut short loses nothing
static inline FILE* arcFileBegin(const char* path, char* beside, size_t size) {
	if ((size_t) snprintf(beside, size, "%s.new", path) >= size) return NULL;
	return arqFopen(beside, "wb");
}
static inline bool arcFileFinish(FILE* f, bool good, const char* beside, const char* path) {
	if (fclose(f)) good = false;
	if (good) good = !rename(beside, path);
	if (!good) remove(beside);
	return good;
}

// What a board keeps: a line that says whose it is, and the bytes
static inline bool arcKeep(const char* path, const char* magic, const void* data, size_t size) {
	char head[32] = "", beside[4096];
	snprintf(head, sizeof head, "%s %s", magic, arcGame.set->name);
	FILE* f = arcFileBegin(path, beside, sizeof beside);
	return f && arcFileFinish(f, fwrite(head, sizeof head, 1, f) == 1 && fwrite(data, size, 1, f) == 1, beside, path);
}
static inline bool arcBring(const char* path, const char* magic, void* data, size_t size) {
	char head[32] = "", want[32] = "";
	snprintf(want, sizeof want, "%s %s", magic, arcGame.set->name);
	FILE* f = arqFopen(path, "rb");
	uint8_t* const read = f ? malloc(size) : NULL;
	bool const good = read && fread(head, sizeof head, 1, f) == 1 && !memcmp(head, want, sizeof head) && fread(read, size, 1, f) == 1;
	if (good) memcpy(data, read, size);
	free(read);
	if (f) fclose(f);
	return good;
}

#endif

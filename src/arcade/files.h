/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_FILES_H
#define ARC_FILES_H
#include "inplace.h"

#include <stdbool.h>
#include <stdio.h>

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

#endif

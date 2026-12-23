/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// A set's zip or 7z: its files listed with their checksums, and read whole.

#ifndef ARQPSX_ARCADE_ARCHIVE_H
#define ARQPSX_ARCADE_ARCHIVE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct ArcMember {
	uint32_t crc, name;  // name: the CRC-32 of its name in lower case, without its folders
	uint32_t size;
	uint32_t index;
};
struct ArcArchive {
	struct ArcMember* members;
	int count;
	void* zip;           // miniz's reader, or NULL
	void* seven;         // the 7z reader, or NULL
};

bool arcArchiveOpen(struct ArcArchive* a, const char* path);
void arcArchiveClose(struct ArcArchive* a);
// The member with this checksum and size, NULL for none; or the one with this name and size.
const struct ArcMember* arcArchiveFind(const struct ArcArchive* a, uint32_t crc, uint32_t size);
const struct ArcMember* arcArchiveNamed(const struct ArcArchive* a, uint32_t name, uint32_t size);
uint8_t* arcArchiveRead(struct ArcArchive* a, const struct ArcMember* m);  // malloc'd, NULL when it's damaged
// The zip or 7z called name (without its ending, in any case) in folder
bool arcArchiveIn(const char* folder, const char* name, char* path, size_t size);
uint32_t arcNameCrc(const char* name, size_t length);

#endif

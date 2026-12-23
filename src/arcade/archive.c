/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#include "archive.h"
#include "../../arqulators/common/crc32.h"  // (zlib has one of the same name)
#include "miniz.h"

#include "7zip/7z.h"
#include "7zip/7zCrc.h"
#include "7zip/7zFile.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

uint32_t arcNameCrc(const char* name, size_t length) {
	char lower[256];
	length = length < sizeof(lower) ? length : sizeof(lower);
	for (size_t i = 0; i < length; i++) {
		lower[i] = (char) tolower((unsigned char) name[i]);
	}
	return arqCrc32(lower, length);
}

static uint32_t baseCrc(const char* path) {
	for (const char* p = path; *p; p++) {
		if (*p == '/' || *p == '\\') {
			path = p + 1;
		}
	}
	return arcNameCrc(path, strlen(path));
}

static bool add(struct ArcArchive* a, struct ArcMember m) {
	if (!(a->count & (a->count - 1))) {  // (room for 1, 2, 4, 8...)
		struct ArcMember* more = realloc(a->members, sizeof(m) * (a->count ? 2u * (unsigned) a->count : 1));
		if (!more) {
			return false;
		}
		a->members = more;
	}
	a->members[a->count++] = m;
	return true;
}

static size_t readAt(void* file, mz_uint64 at, void* to, size_t size) {
	return fseeko(file, (off_t) at, SEEK_SET) ? 0 : fread(to, 1, size, file);
}

static bool openZip(struct ArcArchive* a, const char* path) {
	mz_zip_archive* const zip = calloc(1, sizeof(*zip));
	FILE* const file = fopen(path, "rb");
	off_t const size = file && !fseeko(file, 0, SEEK_END) ? ftello(file) : 0;
	if (zip) {
		zip->m_pRead = readAt, zip->m_pIO_opaque = file;
	}
	if (!zip || size <= 0 || !mz_zip_reader_init(zip, (mz_uint64) size, 0)) {
		free(zip);
		if (file) {
			fclose(file);
		}
		return false;
	}
	a->zip = zip;
	for (mz_uint i = 0; i < mz_zip_reader_get_num_files(zip); i++) {
		mz_zip_archive_file_stat s;
		if (mz_zip_reader_file_stat(zip, i, &s) && !s.m_is_directory && s.m_uncomp_size <= UINT32_MAX) {
			add(a, (struct ArcMember) { s.m_crc32, baseCrc(s.m_filename), (uint32_t) s.m_uncomp_size, i });
		}
	}
	return true;
}

struct Seven {
	CFileInStream file;
	CLookToRead2 look;
	CSzArEx db;
	uint32_t block;       // the solid block unpacked last, which holds many files
	Byte* data;
	size_t dataSize;
};
static void* sevenAlloc(ISzAllocPtr p, size_t size) {
	(void) p;
	return size ? malloc(size) : NULL;
}
static void sevenFree(ISzAllocPtr p, void* data) {
	(void) p;
	free(data);
}
static const ISzAlloc allocator = { sevenAlloc, sevenFree };

static void closeSeven(struct Seven* s) {
	SzArEx_Free(&s->db, &allocator);
	free(s->data);
	free(s->look.buf);
	File_Close(&s->file.file);
	free(s);
}

static bool openSeven(struct ArcArchive* a, const char* path) {
	struct Seven* const s = calloc(1, sizeof(*s));
	if (!s || InFile_Open(&s->file.file, path)) {
		free(s);
		return false;
	}
	FileInStream_CreateVTable(&s->file);
	LookToRead2_CreateVTable(&s->look, False);
	s->look.bufSize = 1 << 18;
	s->look.buf = malloc(s->look.bufSize);
	s->look.realStream = &s->file.vt;
	LookToRead2_Init(&s->look);
	CrcGenerateTable();
	SzArEx_Init(&s->db);
	s->block = 0xFFFFFFFF;
	if (!s->look.buf || SzArEx_Open(&s->db, &s->look.vt, &allocator, &allocator) != SZ_OK) {
		closeSeven(s);
		return false;
	}
	a->seven = s;
	for (uint32_t i = 0; i < s->db.NumFiles; i++) {
		uint16_t wide[512];
		size_t const length = SzArEx_GetFileNameUtf16(&s->db, i, NULL);
		if (SzArEx_IsDir(&s->db, i) || !length || length > 512 || !SzBitWithVals_Check(&s->db.CRCs, i) ||
			SzArEx_GetFileSize(&s->db, i) > UINT32_MAX) {
			continue;
		}
		char name[512];
		SzArEx_GetFileNameUtf16(&s->db, i, wide);
		for (size_t k = 0; k < length; k++) {
			name[k] = wide[k] < 128 ? (char) wide[k] : '?';
		}
		add(a, (struct ArcMember) { s->db.CRCs.Vals[i], baseCrc(name), (uint32_t) SzArEx_GetFileSize(&s->db, i), i });
	}
	return true;
}

bool arcArchiveOpen(struct ArcArchive* a, const char* path) {
	memset(a, 0, sizeof(*a));
	size_t const n = strlen(path);
	return n > 3 && !strcasecmp(path + n - 3, ".7z") ? openSeven(a, path) : openZip(a, path);
}

void arcArchiveClose(struct ArcArchive* a) {
	if (a->zip) {
		FILE* const file = ((mz_zip_archive*) a->zip)->m_pIO_opaque;
		mz_zip_reader_end(a->zip);
		fclose(file);
		free(a->zip);
	}
	if (a->seven) {
		closeSeven(a->seven);
	}
	free(a->members);
	memset(a, 0, sizeof(*a));
}

const struct ArcMember* arcArchiveFind(const struct ArcArchive* a, uint32_t crc, uint32_t size) {
	for (int i = 0; i < a->count; i++) {
		if (a->members[i].crc == crc && a->members[i].size == size) {
			return &a->members[i];
		}
	}
	return NULL;
}

const struct ArcMember* arcArchiveNamed(const struct ArcArchive* a, uint32_t name, uint32_t size) {
	for (int i = 0; i < a->count; i++) {
		if (a->members[i].name == name && a->members[i].size == size) {
			return &a->members[i];
		}
	}
	return NULL;
}

uint8_t* arcArchiveRead(struct ArcArchive* a, const struct ArcMember* m) {
	uint8_t* const data = malloc(m->size ? m->size : 1);
	if (!data) {
		return NULL;
	}
	if (a->zip && mz_zip_reader_extract_to_mem(a->zip, m->index, data, m->size, 0)) {
		return data;
	}
	if (a->seven) {
		struct Seven* const s = a->seven;
		size_t offset = 0, size = 0;
		if (SzArEx_Extract(&s->db, &s->look.vt, m->index, &s->block, &s->data, &s->dataSize, &offset, &size, &allocator, &allocator) == SZ_OK &&
			size == m->size) {
			memcpy(data, s->data + offset, size);
			return data;
		}
	}
	free(data);
	return NULL;
}

bool arcArchiveIn(const char* folder, const char* name, char* path, size_t size) {
	DIR* const d = opendir(*folder ? folder : ".");
	bool found = false;
	size_t const n = strlen(name);
	for (struct dirent* e; d && !found && (e = readdir(d));) {
		const char* const end = e->d_name + n;
		if (strlen(e->d_name) > n && !strncasecmp(e->d_name, name, n) && (!strcasecmp(end, ".zip") || !strcasecmp(end, ".7z"))) {
			found = snprintf(path, size, "%s/%s", *folder ? folder : ".", e->d_name) < (int) size;
		}
	}
	if (d) {
		closedir(d);
	}
	return found;
}

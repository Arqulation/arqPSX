/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// A set found in what the player has, however it was packed. Its files are looked for by checksum, first in
// the file opened, then in the zips of the sets it comes from beside it and in the system folder:
//   split       a clone's zip holds only what differs, and its parent's the rest
//   merged      the parent's zip holds every clone's files too, in folders or not
//   non-merged  each zip holds everything
// None of these is asked about: whatever a zip holds is what is found in it. A disc is a CHD in a folder with its set's name,
// or beside the zip; it can be opened itself, with the zips a folder up or beside it.

#include "archive.h"
#include "sets.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "sets.inc"

struct ArcGame arcGame;

enum { ARCHIVES = 8 };
static struct ArcArchive archives[ARCHIVES];
static int archiveCount;
static char gamePath[4096], systemPath[4096];

static void folderOf(const char* path, char* folder, size_t size) {
	snprintf(folder, size, "%s", path);
	char* const slash = strrchr(folder, '/');
	if (slash == folder) {
		slash[1] = 0;
	} else if (slash) {
		*slash = 0;
	} else {
		*folder = 0;
	}
}

static void nameOf(const char* path, char* name, size_t size) {
	const char* const slash = strrchr(path, '/');
	snprintf(name, size, "%s", slash ? slash + 1 : path);
	char* const dot = strrchr(name, '.');
	if (dot) {
		*dot = 0;
	}
}

const struct ArcSet* arcSetNamed(const char* name) {
	for (int i = 0; i < arcSetCount; i++) {
		if (!strcasecmp(arcSets[i].name, name)) {
			return &arcSets[i];
		}
	}
	return NULL;
}

// Whether every file a set needs is in the archives, by checksum
static bool complete(const struct ArcSet* set, const struct ArcArchive* a, int count) {
	int files = 0;
	for (unsigned r = 0; r < set->regions; r++) {
		const struct ArcRegion* region = &arcRegions[set->firstRegion + r];
		for (unsigned i = 0; !region->optional && i < region->count; i++) {
			const struct ArcRom* rom = &arcRoms[region->first + i];
			if (rom->op != ARC_ROM_LOAD || rom->flags & ARC_ROM_NODUMP || (rom->bios && rom->bios != set->bios + 1u)) {
				continue;
			}
			bool found = false;
			for (int k = 0; k < count && !found; k++) {
				found = arcArchiveFind(&a[k], rom->crc, rom->size);
			}
			if (!found) {
				return false;
			}
			files++;
		}
	}
	return files > 0;
}

static const char* discOf(const struct ArcSet* set) {
	for (unsigned r = 0; r < set->regions; r++) {
		const struct ArcRegion* const region = &arcRegions[set->firstRegion + r];
		if (region->count && arcRoms[region->first].op == ARC_ROM_DISC) {
			return arcStrings[arcRoms[region->first].name];
		}
	}
	return NULL;
}

// Which of a game's discs a region is, by when it's used: -1 for one that nothing here plays yet
static int discPlace(const struct ArcRegion* region) {
	static const char* const places[ARC_DISCS] = { "install", "install2", "runtime" };
	for (int i = 0; i < ARC_DISCS; i++) {
		if (!strcmp(arcTags[region->tag], places[i])) {
			return i;
		}
	}
	if (!strcmp(arcTags[region->tag], "cdrom") || !strcmp(arcTags[region->tag], "cdxa_pcb:ata:0:cdrom") || !strcmp(arcTags[region->tag], "ata:0:cdrom")) {
		return 0;  // (Twinkle's program, with its sounds on the hard disk, whose other disc is the external player's film; System 12's CD board; or System 10's drive)
	}
	if (!strncmp(arcTags[region->tag], "pccard:", 7)) {
		return 0;  // (a G-NET's card)
	}
	return !strcmp(arcTags[region->tag], "ata:0:hdd") || !strcmp(arcTags[region->tag], "harddisk") ? ARC_DISCS - 1 : -1;  // (a hard disk is all its board has)
}

static bool isDisc(const char* path) {
	const char* const dot = strrchr(path, '.');
	return dot && !strcasecmp(dot, ".chd");
}

static bool exists(const char* path) {
	FILE* const f = fopen(path, "rb");
	if (f) {
		fclose(f);
	}
	return f;
}

// A set's disc: in a folder of its own or of a set it comes from, or among the zips
static bool discNamed(const struct ArcSet* set, const char* disc, char* path, size_t size) {
	char folder[4096];
	folderOf(gamePath, folder, sizeof(folder));
	for (int pass = 0; pass < 2; pass++) {
		const char* const in = pass ? systemPath : folder;
		const char* const slash = *in ? "/" : "";
		if (pass && !*in) {
			break;
		}
		for (const struct ArcSet* s = set; s; s = s->parent >= 0 ? &arcSets[s->parent] : NULL) {
			if (snprintf(path, size, "%s%s%s/%s.chd", in, slash, s->name, disc) < (int) size && exists(path)) {
				return true;
			}
		}
		if (snprintf(path, size, "%s%s%s.chd", in, slash, disc) < (int) size && exists(path)) {
			return true;
		}
	}
	*path = 0;
	return false;
}

// Sets that differ only in their cartridge list the same image under names of their own, and a collection
// keeps it once: by its checksum, it's looked for under the others' names too.
static bool findDisc(const struct ArcSet* set, const struct ArcRom* rom, char* path, size_t size) {
	if (discNamed(set, arcStrings[rom->name], path, size)) {
		return true;
	}
	for (int i = 0; rom->crc && i < arcSetCount; i++) {
		for (unsigned r = 0; r < arcSets[i].regions; r++) {
			const struct ArcRegion* const region = &arcRegions[arcSets[i].firstRegion + r];
			const struct ArcRom* const other = region->count ? &arcRoms[region->first] : NULL;
			if (other && other->op == ARC_ROM_DISC && other->crc == rom->crc && discNamed(&arcSets[i], arcStrings[other->name], path, size)) {
				return true;
			}
		}
	}
	return false;
}

// The disc of the box that links cabinets, from another version of the same game: for a set whose own was never dumped
static bool otherUnitDisc(const struct ArcSet* set, char* path, size_t size) {
	// (the first version's own parent is the board's BIOS)
	int const self = (int) (set - arcSets), family = set->parent >= 0 && arcSets[set->parent].parent >= 0 ? set->parent : self;
	for (int i = 0; i < arcSetCount; i++) {
		if (i == self || (i != family && arcSets[i].parent != family)) {
			continue;
		}
		for (unsigned r = 0; r < arcSets[i].regions; r++) {
			const struct ArcRegion* const region = &arcRegions[arcSets[i].firstRegion + r];
			if (region->count && !strcmp(arcTags[region->tag], "multisession") && arcRoms[region->first].crc
			 && findDisc(&arcSets[i], &arcRoms[region->first], path, size)) {
				return true;
			}
		}
	}
	return false;
}

static int root(const struct ArcSet* set) {
	while (set->parent >= 0) {
		set = &arcSets[set->parent];
	}
	return (int) (set - arcSets);
}

int arcSetsIn(const char* path, const struct ArcSet** found, int most) {
	char name[256];
	nameOf(path, name, sizeof(name));
	const struct ArcSet* const named = arcSetNamed(name);
	int count = 0;
	if (isDisc(path)) {  // the set its folder is called, then the others with this disc
		char folder[4096], in[256];
		folderOf(path, folder, sizeof(folder));
		nameOf(folder, in, sizeof(in));
		const struct ArcSet* const first = arcSetNamed(in);
		for (int pass = 0; pass < 2; pass++) {
			for (int i = 0; i < arcSetCount && count < most; i++) {
				const char* const disc = discOf(&arcSets[i]);
				if (disc && (&arcSets[i] == first) == !pass && !strcasecmp(disc, name)) {
					found[count++] = &arcSets[i];
				}
			}
		}
		return count;
	}
	if (named && most) {
		found[count++] = named;
	}
	// A clone's own zip is that clone, whatever else it happens to complete.
	if (named && named->parent >= 0) {
		return count;
	}
	struct ArcArchive a;
	if (!arcArchiveOpen(&a, path)) {
		return count;
	}
	for (int i = 0; i < arcSetCount && count < most; i++) {
		const struct ArcSet* const set = &arcSets[i];
		if (set != named && (!named || root(set) == root(named)) && complete(set, &a, 1)) {
			found[count++] = set;
		}
	}
	// (A zip named after a set but holding only other versions of it offers just those.)
	if (named && count > 1 && !complete(named, &a, 1)) {
		memmove(found, found + 1, sizeof(*found) * (size_t) --count);
	}
	arcArchiveClose(&a);
	return count;
}

static void openBeside(const char* name) {
	char folder[4096], path[4096 + 512];
	folderOf(gamePath, folder, sizeof(folder));
	if (archiveCount < ARCHIVES && (arcArchiveIn(folder, name, path, sizeof(path)) ||
			(*systemPath && arcArchiveIn(systemPath, name, path, sizeof(path)))) && strcmp(path, gamePath) &&
		arcArchiveOpen(&archives[archiveCount], path)) {
		archiveCount++;
	}
}

static void closeAll(void) {
	while (archiveCount) {
		arcArchiveClose(&archives[--archiveCount]);
	}
}

void arcGameUnload(void) {
	for (int i = 0; i < arcGame.memories; i++) {
		free(arcGame.memory[i].data);
	}
	memset(&arcGame, 0, sizeof(arcGame));
	closeAll();
}

struct ArcMemory* arcMemory(const char* tag) {
	for (int i = 0; i < arcGame.memories; i++) {
		if (!strcmp(arcTags[arcGame.memory[i].tag], tag)) {
			return &arcGame.memory[i];
		}
	}
	return NULL;
}

// A file by its checksum in any of the archives, or failing that by its name. in: the archive it's in
static const struct ArcMember* find(uint32_t crc, uint32_t name, uint32_t size, struct ArcArchive** in, bool* byName) {
	for (int pass = 0; pass < 2; pass++) {
		for (int k = 0; k < archiveCount; k++) {
			const struct ArcMember* const m = pass ? arcArchiveNamed(&archives[k], name, size) : arcArchiveFind(&archives[k], crc, size);
			if (m) {
				*in = &archives[k];
				*byName = pass;
				return m;
			}
		}
	}
	return NULL;
}

static void spread(struct ArcMemory* to, const struct ArcRom* rom, const uint8_t* from) {
	uint32_t const group = rom->group, stride = group + rom->skip, flip = rom->flags & ARC_ROM_SWAP ? group - 1 : 0;
	for (uint32_t i = 0; i < rom->length; i++) {
		uint64_t const at = rom->offset + (uint64_t) (i / group) * stride + ((i % group) ^ flip);
		if (at < to->size) {
			to->data[at] = from[i];
		}
	}
}

struct Missing {
	int count;
	char list[200];
	bool undumped;  // where the program starts was never dumped
};

static void miss(struct Missing* m, const struct ArcRom* rom) {
	size_t const n = strlen(m->list);
	m->count++;
	if (n + 24 < sizeof(m->list)) {
		snprintf(m->list + n, sizeof(m->list) - n, "%s%08x (%u KB)", n ? ", " : "", rom->crc, rom->size / 1024);
	} else if (n && m->list[n - 1] != '.') {
		snprintf(m->list + n, sizeof(m->list) - n, "...");
	}
}

// A memory filled from its list. False when there's no memory for it.
static bool fill(const struct ArcRegion* region, struct ArcMemory* to, struct Missing* missing) {
	to->tag = region->tag;
	to->size = region->size;
	to->data = malloc(region->size ? region->size : 1);
	if (!to->data) {
		return false;
	}
	memset(to->data, region->fill, region->size);
	uint8_t* file = NULL;
	uint32_t size = 0, at = 0;
	bool skipping = false;  // (the rows after a LOAD for another system BIOS go with it)
	for (unsigned i = 0; i < region->count; i++) {
		const struct ArcRom* const rom = &arcRoms[region->first + i];
		if (rom->op == ARC_ROM_LOAD) {
			skipping = rom->bios && rom->bios != arcGame.bios + 1u;
		}
		if (skipping) {
			continue;
		}
		if (rom->op == ARC_ROM_FILL) {
			for (uint32_t k = 0; k < rom->length && rom->offset + (uint64_t) k < to->size; k++) {
				to->data[rom->offset + k] = (uint8_t) rom->crc;
			}
			continue;
		}
		if (rom->op == ARC_ROM_COPY) {
			for (int m = 0; m < arcGame.memories; m++) {
				const struct ArcMemory* const from = &arcGame.memory[m];
				const char* const tag = arcTags[from->tag];
				if (arcNameCrc(tag, strlen(tag)) == rom->name && (uint64_t) rom->crc + rom->length <= from->size &&
					(uint64_t) rom->offset + rom->length <= to->size) {
					memmove(to->data + rom->offset, from->data + rom->crc, rom->length);
				}
			}
			continue;
		}
		if (rom->op == ARC_ROM_LOAD) {
			free(file);
			file = NULL;
			size = rom->size, at = 0;
			struct ArcArchive* in = NULL;
			bool byName = false;
			const struct ArcMember* const m = rom->flags & ARC_ROM_NODUMP ? NULL : find(rom->crc, rom->name, rom->size, &in, &byName);
			file = m ? arcArchiveRead(in, m) : NULL;
			if (!file) {
				if (!(rom->flags & ARC_ROM_NODUMP)) {
					miss(missing, rom);
				} else if (!strcmp(arcTags[region->tag], "maincpu") && rom->offset < 2) {
					missing->undumped = true;
				}
				continue;
			}
			arcGame.renamed += byName;
			arcGame.badDumps += (rom->flags & ARC_ROM_BADDUMP) != 0;
		}
		at = rom->op == ARC_ROM_RELOAD ? 0 : at;
		if (file && rom->op != ARC_ROM_IGNORE && at + (uint64_t) rom->length <= size) {
			spread(to, rom, file + at);
		}
		at += rom->length;
	}
	free(file);
	return true;
}

static bool fail(char* problem, size_t size, const char* format, ...) {
	va_list args;
	va_start(args, format);
	vsnprintf(problem, size, format, args);
	va_end(args);
	arcGameUnload();
	return false;
}

bool arcGameLoad(const struct ArcSet* set, const char* path, const char* systemFolder, char* problem, size_t size) {
	arcGameUnload();
	*problem = 0;
	snprintf(gamePath, sizeof(gamePath), "%s", path);
	snprintf(systemPath, sizeof(systemPath), "%s", systemFolder ? systemFolder : "");
	arcGame.set = set;
	arcGame.bios = set->bios;
	if (isDisc(path)) {
		folderOf(path, gamePath, sizeof(gamePath));  // (so that the zips are looked for a folder up)
		openBeside(set->name);
		bool any = archiveCount;
		for (int p = set->parent; p >= 0 && !any; p = arcSets[p].parent) {
			openBeside(arcSets[p].name);
			any = archiveCount;
			closeAll();
		}
		if (!any) {
			snprintf(gamePath, sizeof(gamePath), "%s", path);
			openBeside(set->name);
		}
	} else if (arcArchiveOpen(&archives[0], path)) {
		archiveCount = 1;
	} else {
		return fail(problem, size, "the file couldn't be read as a zip or a 7z");
	}
	bool parentThere = set->parent < 0;
	for (int p = set->parent; p >= 0; p = arcSets[p].parent) {
		int const before = archiveCount;
		openBeside(arcSets[p].name);
		parentThere |= archiveCount > before;
	}
	struct Missing missing = { 0 }, extra = { 0 };
	static char discs[ARC_DISCS][4096];
	memset(discs, 0, sizeof(discs));
	for (unsigned r = 0; r < set->regions; r++) {
		const struct ArcRegion* const region = &arcRegions[set->firstRegion + r];
		if (region->optional) {
			continue;
		}
		if (region->count && arcRoms[region->first].op == ARC_ROM_DISC) {
			const char* const disc = arcStrings[arcRoms[region->first].name];
			char found[4096];
			int const place = discPlace(region);
			if (!strcmp(arcTags[region->tag], "multisession") && findDisc(set, &arcRoms[region->first], found, sizeof(found))) {
				snprintf(arcGame.unitDisc, sizeof(arcGame.unitDisc), "%s", found);
			}
			if (place < 0) {
				continue;
			}
			if (findDisc(set, &arcRoms[region->first], found, sizeof(found))) {
				snprintf(discs[place], sizeof(discs[place]), "%s", found);
			} else if (!isDisc(path)) {
				return fail(problem, size, "the disc of \"%s\" is missing: %s.chd, in a folder called %s beside the zip", set->name, disc, set->name);
			}
			continue;
		}
		if (arcGame.memories == ARC_MEMORIES || !fill(region, &arcGame.memory[arcGame.memories], &missing)) {
			return fail(problem, size, "out of memory");
		}
		arcGame.memories++;
	}
	(void) extra;
	if (set->board == ARC_BOARD_SYS573 && !*arcGame.unitDisc) {
		arcGame.unitStandIn = otherUnitDisc(set, arcGame.unitDisc, sizeof(arcGame.unitDisc));
	}
	for (int i = 0; i < ARC_DISCS; i++) {
		if (*discs[i]) {
			memcpy(arcGame.discs[arcGame.discCount++], discs[i], sizeof(discs[i]));
		}
	}
	if (!arcGame.discCount && isDisc(path)) {
		snprintf(arcGame.discs[arcGame.discCount++], sizeof(arcGame.discs[0]), "%s", path);
	}
	if (missing.undumped) {
		return fail(problem, size, "\"%s\" can't run anywhere yet: the start of its program was never read out of a board", set->name);
	}
	if (missing.count) {
		return fail(problem, size, "%d of the files of \"%s\" %s missing (by checksum: %s)%s%s", missing.count, set->name,
			missing.count == 1 ? "is" : "are", missing.list, parentThere ? "" : "; its parent's zip isn't beside it: ",
			parentThere ? "" : arcSets[set->parent].name);
	}
	if (arcGame.renamed) {
		snprintf(problem, size, "%d file%s found by name, with another checksum than listed", arcGame.renamed, arcGame.renamed == 1 ? "" : "s");
	}
	return true;
}

uint8_t* arcChipFile(const char* zip, uint32_t crc, uint32_t size) {
	for (int pass = 0; pass < 2; pass++) {
		for (int k = 0; k < archiveCount; k++) {
			const struct ArcMember* const m = arcArchiveFind(&archives[k], crc, size);
			if (m) {
				return arcArchiveRead(&archives[k], m);
			}
		}
		if (!pass) {
			openBeside(zip);
		}
	}
	return NULL;
}

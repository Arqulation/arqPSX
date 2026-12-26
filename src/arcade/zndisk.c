/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/zndisk.h"

#include "ata.h"
#include "psx.h"

#include <stdlib.h>
#include <string.h>

// Where the registers are is as MAME's sony/zn.cpp notes it (BSD-3-Clause, see LICENSES/BSD-3-Clause-MAME.txt).

enum { SECOND = 33868800, SETTINGS = 16 };

struct ZnDisk {
	struct Ata ata;
	struct AtaKept kept;
	// VIA's: its settings, whether the disk's interrupt goes on, and the upper half of 32 bits read
	uint8_t settings[SETTINGS], setting, unknown;
	uint16_t irqs, latch;
	// Not in the state:
	struct AtaDisk* disk;
	int64_t changedAt;
	bool dirty, atari;
};

static uint32_t area(uint32_t a) {  // of Atari's
	return a & ~0xFFFu;
}

bool zndOurs(const struct ZnDisk* d, uint32_t a) {
	if (!d->atari) return a >= 0x1FBFFF80 && a < 0x1FBFFFA0;
	return area(a) == 0x1F7E4000 || area(a) == 0x1F7F4000 || (a & ~3u) == 0x1F7E8000;
}

static uint16_t bytes(struct ZnDisk* d, int64_t now, unsigned reg, unsigned lanes, bool control) {  // two registers of 8 bits
	uint16_t v = 0xFFFF;
	for (unsigned k = 0; k < 2; k++) {
		if (!(lanes >> k & 1)) continue;
		uint8_t const b = !control ? (uint8_t) ataRead(d->disk, &d->ata, &d->kept, reg + k, now) : reg + k == 6 ? ataState(d->disk, &d->ata, now) : 0xFF;
		v = (uint16_t) ((v & ~(0xFF << 8 * k)) | b << 8 * k);
	}
	return v;
}

uint16_t zndRead(struct ZnDisk* d, int64_t now, uint32_t a, unsigned lanes) {
	zndRun(d, now);
	if (!d->atari) {
		unsigned const reg = a >> 1 & 7;
		if (a >= 0x1FBFFF90) return ataRead(d->disk, &d->ata, &d->kept, reg, now);
		return reg == 6 ? ataState(d->disk, &d->ata, now) : 0xFFFF;
	}
	unsigned const at = a & 0xFFE;
	if (area(a) == 0x1F7E8000) return d->irqs;
	if (area(a) == 0x1F7F4000) {
		if (at == 0x1F2) return d->latch;
		if (at != 0x1F0) return 0xFFFF;
		uint16_t const v = zndWord(d, now);
		d->latch = zndWord(d, now);
		return v;
	}
	if (at >= 0x30 && at < 0x40) {
		if (at & 2) return 0;
		return (at >> 2 & 3) == 1 ? d->unknown : (at >> 2 & 3) == 2 ? d->setting : (at >> 2 & 3) == 3 && d->setting < SETTINGS ? d->settings[d->setting] : 0;
	}
	if (at == 0x1F0) return zndWord(d, now);
	if (at > 0x1F0 && at < 0x1F8) return bytes(d, now, at & 7, lanes, false);
	return at >= 0x3F0 && at < 0x3F8 ? bytes(d, now, at & 7, lanes, true) : 0xFFFF;
}

uint16_t zndWord(struct ZnDisk* d, int64_t now) {
	return ataRead(d->disk, &d->ata, &d->kept, ATA_DATA, now);
}

static void put(struct ZnDisk* d, int64_t now, unsigned reg, uint16_t v) {
	ataWrite(d->disk, &d->ata, &d->kept, reg, v, now);
}

void zndWrite(struct ZnDisk* d, int64_t now, uint32_t a, uint16_t v, uint16_t mask) {
	zndRun(d, now);
	if (!d->atari) {
		unsigned const reg = a >> 1 & 7;
		if (a >= 0x1FBFFF90) put(d, now, reg, reg ? v & 0xFF : v);
		else if (reg == 6) ataControl(d->disk, &d->ata, (uint8_t) v, now);
		return;
	}
	unsigned const at = a & 0xFFE;
	if (area(a) == 0x1F7E8000) {
		if (!(a & 2)) d->irqs = (uint16_t) ((d->irqs & ~mask) | (v & mask));
	} else if (area(a) == 0x1F7F4000) {
	} else if (at >= 0x30 && at < 0x40) {
		if (at & 2) return;
		if ((at >> 2 & 3) == 1) d->unknown = (uint8_t) v;
		if ((at >> 2 & 3) == 2) d->setting = (uint8_t) v;
		if ((at >> 2 & 3) == 3 && d->setting < SETTINGS) d->settings[d->setting] = (uint8_t) v;
	} else if (at == 0x1F0) {
		put(d, now, ATA_DATA, v);
	} else if (at > 0x1F0 && at < 0x1F8) {
		if (mask & 0xFF) put(d, now, at & 7, v & 0xFF);
		if (mask >> 8) put(d, now, (at & 7) + 1, v >> 8);
	} else if (at == 0x3F6 && (mask & 0xFF)) {
		ataControl(d->disk, &d->ata, (uint8_t) v, now);
	}
}

int64_t zndRun(struct ZnDisk* d, int64_t now) {
	while (d->ata.due <= now) {
		bool const writes = d->ata.command == 0x30 || d->ata.command == 0x31 || d->ata.command == 0xC5;
		ataHappen(d->disk, &d->ata, &d->kept, now);
		if (writes) d->dirty = true, d->changedAt = now;
	}
	return d->ata.due;
}

bool zndIrq(const struct ZnDisk* d) {
	return ataIrq(&d->ata) && (!d->atari || d->irqs & 1);
}

uint32_t zndRises(const struct ZnDisk* d) {
	return d->ata.rises;
}

void zndReset(struct ZnDisk* d, int64_t now) {
	ataPower(d->disk, &d->ata);
	ataFrame(&d->ata, -now);
	memset(d->settings, 0, sizeof d->settings);
	d->setting = d->unknown = 0;
	d->irqs = d->latch = 0;
}

struct ZnDisk* zndCreate(const char* path, int64_t now, bool atari, char* problem, size_t size) {
	struct ZnDisk* d = calloc(1, sizeof *d);
	if (!d) return NULL;
	d->atari = atari;
	if (!(d->disk = ataOpen(path, SECOND, problem, size))) {
		free(d);
		return NULL;
	}
	zndReset(d, now);
	return d;
}
void zndDestroy(struct ZnDisk* d) {
	if (!d) return;
	ataClose(d->disk);
	free(d);
}

// --- what's kept

void zndState(struct ZnDisk* d, struct SaveState* s, int64_t now) {
	STATE(s, d->ata);
	STATE(s, d->kept);
	STATE(s, d->settings);
	STATE(s, d->setting);
	STATE(s, d->unknown);
	STATE(s, d->irqs);
	STATE(s, d->latch);
	if (!s->load || !s->data) return;
	ataLoaded(d->disk, &d->ata);
	ataKeptLoaded(&d->kept);
	if (d->ata.due != INT64_MAX) d->ata.due = stateClamp(d->ata.due, now - SECOND, now + SECOND);
	d->ata.turned = stateClamp(d->ata.turned, now - 60 * (int64_t) SECOND, now);
	d->dirty = true, d->changedAt = now;  // (what's written may be older or newer than what's in the settings' file)
}

int64_t zndDirty(const struct ZnDisk* d, int64_t now) {
	return d->dirty ? now - d->changedAt + 1 : 0;
}
bool zndSave(struct ZnDisk* d, FILE* f) {
	struct AtaKept* k = &d->kept;
	bool const good = fwrite(&k->count, sizeof k->count, 1, f) == 1 && fwrite(k->numbers, sizeof *k->numbers, k->count, f) == k->count
		&& fwrite(k->data, sizeof *k->data, k->count, f) == k->count;
	if (good) d->dirty = false;
	return good;
}
bool zndLoad(struct ZnDisk* d, FILE* f) {
	struct AtaKept* k = &d->kept;
	bool const good = fread(&k->count, sizeof k->count, 1, f) == 1 && k->count <= ATA_KEPT && fread(k->numbers, sizeof *k->numbers, k->count, f) == k->count
		&& fread(k->data, sizeof *k->data, k->count, f) == k->count;
	if (!good) memset(k, 0, sizeof *k);
	d->dirty = false;
	return good;
}

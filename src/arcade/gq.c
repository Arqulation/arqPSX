/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/gq.h"

#include "arcade/eeprom93.h"
#include "arcade/files.h"
#include "arcade/gqsound.h"
#include "arcade/namco.h"
#include "arcade/scsi.h"
#include "arcade/sets.h"
#include "psx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The memory map and what's wired to its ports are as MAME's konami/konamigq.cpp notes them.

enum { SECOND = 33868800, DISK = 0, GUNS = 3 };

struct Gq {
	struct Scsi scsi;
	struct ScsiLink link;
	struct ScsiDisk disk;
	struct Eeprom93 eeprom;
	uint16_t aim[GUNS][2];
	uint32_t held[4];
	struct GqSound* sound;
	// Not in the state:
	int64_t dirtyAt, writtenAt;
	bool dirty, written, log;
};

void gqDmaPump(struct Psx* p) {
	struct Gq* s = p->gq;
	scsiPump(p, &s->scsi, &s->link);
	if (s->disk.changed) s->disk.changed = false, s->written = true, s->writtenAt = p->cycles;
}
void gqRun(struct Psx* p) {
	scsiRun(&p->gq->scsi, p->cycles);
	gqDmaPump(p);
}

uint16_t gqRead(struct Psx* p, uint32_t a) {
	struct Gq* s = p->gq;
	a &= 0x1FFFFFFF;
	unsigned const high = a & 2 ? 16 : 0;
	if (a < 0x1F000020) {
		uint16_t const v = scsiRead(&s->scsi, p->cycles, a >> 1 & 15);
		gqDmaPump(p);
		return v;
	}
	if (a >= 0x1F300000 && a < 0x1F600000) return gqsPcmRead(s->sound, (a - 0x1F300000) >> 1);
	if (a >= 0x1F100000 && a < 0x1F100020) return gqsRead(s->sound, p->cycles, a >> 1 & 7);
	if (a >= 0x1F200000 && a < 0x1F230000 && !(a & 0x7FFC)) return high ? 0 : s->aim[a >> 16 & 3][a >> 15 & 1];
	if (a >= 0x1F680000 && a < 0x1F680010) return (a >> 1 & 3) == 1 ? 5 : 0;  // an MB89371 with nothing on either line: ready to send, and done
	switch (a & ~3u) {
	case 0x1F230000: return (uint16_t) (namcoPort("P1_P2", 0xFFFFFFFF, s->held, 0) >> high);
	case 0x1F230004: return (uint16_t) (namcoPort("P3_SERVICE", 0xFFFFFFFF, s->held, 0) >> high);
	case 0x1F238000: return high ? (uint16_t) (0xFFFE | s->eeprom.out) : (uint16_t) namcoPort("DSW", 0xFFFFFFFF, s->held, 0);
	}
	if (s->log) fprintf(stderr, "gq: read %08x at %08x\n", a, p->cpu.pc);
	return 0;
}

void gqWrite(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask) {
	struct Gq* s = p->gq;
	a &= 0x1FFFFFFF;
	if (a < 0x1F000020) {
		if (!(mask & 0xFF)) return;
		scsiWrite(&s->scsi, p->cycles, a >> 1 & 15, (uint8_t) v);
		gqDmaPump(p);
		return;
	}
	if (a >= 0x1F300000 && a < 0x1F600000) {
		if (mask & 0xFF) gqsPcmWrite(s->sound, p->cycles, (a - 0x1F300000) >> 1, (uint8_t) v);
		return;
	}
	if (a >= 0x1F100000 && a < 0x1F100020) {
		if (mask & 0xFF) gqsWrite(s->sound, p->cycles, a >> 1 & 7, (uint8_t) v);
		return;
	}
	if (a == 0x1F180000) {
		if (!(mask & 0xFF)) return;
		if (eeprom93Lines(&s->eeprom, v & 1, v >> 1 & 1, v >> 2 & 1)) s->dirty = true, s->dirtyAt = p->cycles;
		gqsHold(s->sound, p->cycles, !(v & 0x40));
		return;
	}
	// (lamps, the guns' triggers, a watchdog, and the serial ports)
	if ((a & ~3u) == 0x1F198000 || (a & ~3u) == 0x1F1A0000 || (a & ~3u) == 0x1F780000 || a == 0x1F180002 || (a >= 0x1F680000 && a < 0x1F680014)) return;
	if (s->log) fprintf(stderr, "gq: write %08x = %04x (%04x) at %08x\n", a, v, mask, p->cpu.pc);
}

void gqAudio(struct Psx* p, int16_t* samples, int n) {
	gqsMix(p->gq->sound, p->cycles, samples, n);
}
void gqInput(struct Psx* p, int player, uint32_t held) {
	p->gq->held[player & 3] = held;
}
void gqGun(struct Psx* p, int player, float x, float y) {
	if (player < 0 || player >= GUNS || x < 0 || y < 0) return;
	p->gq->aim[player][0] = (uint16_t) (0x7D + x * (0x1BC - 0x7D) + 0.5f);
	p->gq->aim[player][1] = (uint16_t) (y * 0xEF + 0.5f);
}

// --- starting it, and what's kept

void gqReset(struct Psx* p) {
	struct Gq* s = p->gq;
	scsiReset(&s->scsi);
	memset(&s->link, 0, sizeof s->link);
	s->disk.left = s->disk.arm = 0, s->disk.key = s->disk.asc = 0;
	eeprom93Reset(&s->eeprom);
	gqsReset(s->sound, p->cycles);
}

bool gqStart(struct Psx* p, char* problem, size_t size) {
	const struct ArcMemory *program = arcMemory("maincpu:rom"), *settings = arcMemory("eeprom");
	if (!program || program->size != BIOS_SIZE) {
		snprintf(problem, size, "the board's BIOS isn't there");
		return false;
	}
	if (arcGame.discCount < 1) {
		snprintf(problem, size, "it needs its hard disk");
		return false;
	}
	struct Gq* s = calloc(1, sizeof *s);
	if (!s) return false;
	s->disk.file = ataOpen(arcGame.discs[0], SECOND, problem, size);
	if (s->disk.file && !(s->sound = gqsCreate(p->cycles))) {
		snprintf(problem, size, "its sound board's files aren't there");
		ataClose(s->disk.file);
		s->disk.file = NULL;
	}
	if (!s->disk.file) {
		free(s);
		return false;
	}
	eeprom93Fill(&s->eeprom, settings ? settings->data : NULL, settings ? settings->size : 0);
	p->gq = s;
	p->board = true;
	scsiInitDisk(&s->scsi, &s->disk, DISK);
	s->log = s->scsi.log = getenv("PSX_ARCLOG") != NULL;
	for (int i = 0; i < GUNS; i++) s->aim[i][0] = 0x11D, s->aim[i][1] = 0x78;
	gqReset(p);
	spuSetBoard(p);
	memcpy(p->bios, program->data, BIOS_SIZE);
	psxRamMegabytes(p, 4);
	p->gpu.rowMask = 1023;  // (2 MB of VRAM; the software renderer at 1x draws it)
	p->softScale = 1;
	p->gpu.isOld = true;
	return true;
}
void gqStop(struct Psx* p) {
	if (!p->gq) return;
	spuSetBoard(NULL);
	gqsDestroy(p->gq->sound);
	ataClose(p->gq->disk.file);
	free(p->gq);
	p->gq = NULL;
	p->board = false;
}

void gqState(struct Psx* p, struct SaveState* s) {
	struct Gq* b = p->gq;
	scsiState(&b->scsi, s, p->cycles);
	STATE(s, b->link);
	STATE(s, b->eeprom);
	STATE(s, b->aim);
	gqsState(b->sound, s, p->cycles);
	if (!s->load || !s->data) return;
	STATE_BOOLS(&b->link.irq);
	b->link.parts &= 3;
	eeprom93Loaded(&b->eeprom);
	b->dirty = true, b->dirtyAt = p->cycles;
}

int64_t gqSettingsDirty(const struct Psx* p) {
	return p->gq->dirty ? p->cycles - p->gq->dirtyAt + 1 : 0;
}
bool gqSaveSettings(struct Psx* p, const char* path) {
	if (!arcKeep(path, "GQEEPROM", p->gq->eeprom.data, sizeof p->gq->eeprom.data)) return false;
	p->gq->dirty = false;
	return true;
}
bool gqLoadSettings(struct Psx* p, const char* path) {
	if (!arcBring(path, "GQEEPROM", p->gq->eeprom.data, sizeof p->gq->eeprom.data)) return false;
	p->gq->dirty = false;
	return true;
}
int64_t gqFlashDirty(const struct Psx* p) {
	return p->gq->written ? p->cycles - p->gq->writtenAt + 1 : 0;
}
bool gqSaveFlash(struct Psx* p, const char* path) {
	if (!arcKeep(path, "GQDISK", &p->gq->disk.kept, sizeof p->gq->disk.kept)) return false;
	p->gq->written = false;
	return true;
}
bool gqLoadFlash(struct Psx* p, const char* path) {
	if (!arcBring(path, "GQDISK", &p->gq->disk.kept, sizeof p->gq->disk.kept)) return false;
	ataKeptLoaded(&p->gq->disk.kept);
	p->gq->written = false;
	return true;
}

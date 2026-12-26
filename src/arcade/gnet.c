/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/gnet.h"

#include "arcade/files.h"
#include "arcade/sets.h"
#include "arcade/znzoom.h"
#include "ata.h"
#include "psx.h"

#include <stdlib.h>
#include <string.h>

// Where things are, how the cards are unlocked and how long the chips take is as MAME's sony/taitogn.cpp,
// bus/pccard/ataflash.cpp, machine/rf5c296.cpp and machine/intelfsh.cpp note it (BSD-3-Clause, see
// LICENSES/BSD-3-Clause-MAME.txt).

enum { SECOND = 33868800, WINDOW = 0x800000, SECTOR = 0x10000, CIS = 0x100, KEY = 5 };
enum { FIRM, SOUND, WAVE0, WAVE1, WAVE2, CHIPS };
enum { WAVE_SIZE = 0x200000, WAVES_SIZE = 3 * WAVE_SIZE, FIRM_SIZE = 0x200000, SOUND_SIZE = 0x80000 };
enum Mode { READS, STATUS, IDENTIFIES, PROGRAMS, ERASES };
enum Lock { OPEN, BY_MEMORY, BY_SECTOR, BY_REGISTERS };  // what a card takes its password in

struct Chip {
	uint8_t* data;
	uint32_t size;
	int64_t readyAt;
	uint8_t mode;
};

struct Gnet {
	struct Chip chips[CHIPS];
	struct Ata ata;
	struct AtaKept kept;
	uint16_t locked;     // for each byte of the password whether it's still to come; or 1
	uint16_t option, cardStatus, control2;
	uint8_t control, control3, index;
	uint8_t bank;        // the window's, 0 to 3
	bool half;           // a word of the card's is read or written by bytes, and this is its second
	uint8_t latch;
	uint16_t came;       // how much of a sector with a password in it
	uint8_t sector[ATA_SECTOR];
	bool takes;
	// Not in the state:
	const uint8_t* eprom;
	uint32_t epromSize;
	uint8_t* memory;     // the chips'
	struct AtaDisk* disk;
	enum Lock lock;
	bool jumper, hasJumper, exact, log;
	uint8_t cis[CIS], key[KEY];
	bool hasKey;
	int64_t flashAt, cardAt;
	bool flashDirty, cardDirty;
};

// --- the flash chips, of 16 bits

static uint16_t chipRead(const struct Chip* c, int64_t now, int which, uint32_t a) {
	switch (c->mode) {
	case IDENTIFIES: {
		uint32_t const word = a >> 1 & 0xFF;
		return word == 0 ? (which == SOUND ? 0x89 : 0xB0) : word == 1 ? (which == SOUND ? 0x4471 : 0xD0) : 0;
	}
	case STATUS: case PROGRAMS: case ERASES: return now >= c->readyAt ? 0x80 : 0;
	}
	a &= c->size - 1;
	return (uint16_t) (c->data[a] | c->data[a + 1] << 8);
}

static void chipErase(struct Gnet* g, struct Chip* c, int which, uint32_t a, int64_t now) {
	uint32_t first = a & (c->size - 1) & ~(uint32_t) (SECTOR - 1), size = SECTOR;
	int64_t time = SECOND;
	if (which == SOUND) {  // (blocks of 16, 8, 8, 96 and then 128 KB)
		a &= c->size - 1;
		if (a < 0x4000) first = 0, size = 0x4000;
		else if (a < 0x8000) first = a & 0x6000, size = 0x2000;
		else if (a < 0x20000) first = 0x8000, size = 0x18000;
		else first = a & 0x60000, size = 0x20000;
		time = SECOND * 3 / (a < 0x8000 ? 10 : 5);
	}
	memset(c->data + first, 0xFF, size);
	c->readyAt = now + (g->exact ? time : time / 50);  // (nobody has to wait for it but in Exact)
	c->mode = STATUS;
}

static void chipWrite(struct Gnet* g, int which, uint32_t a, uint16_t v, int64_t now) {
	struct Chip* c = &g->chips[which];
	if (now < c->readyAt) return;
	uint8_t const mode = c->mode;
	if (mode == PROGRAMS) {
		a &= c->size - 1;
		c->data[a] &= (uint8_t) v, c->data[a + 1] &= (uint8_t) (v >> 8);
		c->mode = STATUS;
	} else if (mode == ERASES && (v & 0xFF) == 0xD0) {
		chipErase(g, c, which, a, now);
	} else switch (v & 0xFF) {
	case 0xFF: c->mode = READS; return;
	case 0x90: c->mode = IDENTIFIES; return;
	case 0x70: case 0x50: c->mode = STATUS; return;
	case 0x40: case 0x10: c->mode = PROGRAMS; return;
	case 0x20: c->mode = ERASES; return;
	default:
		if (g->log) fprintf(stderr, "gnet: flash %d: command %04x at %x\n", which, v, a);
		if (mode == ERASES) c->mode = STATUS;
		return;
	}
	g->flashDirty = true;
	g->flashAt = now;
}

// --- the card

static void cardReset(struct Gnet* g, int64_t now) {
	ataPower(g->disk, &g->ata);
	ataFrame(&g->ata, -now);
	g->option = g->cardStatus = 0;
	g->locked = g->lock == OPEN || !g->hasKey ? 0 : g->lock == BY_MEMORY ? 0x1FF : 1;
	g->half = g->takes = false;
	g->came = 0;
}

static void cardRun(struct Gnet* g, int64_t now) {
	while (g->ata.due <= now) {
		bool const writes = g->ata.command == 0x30 || g->ata.command == 0x31 || g->ata.command == 0xC5;
		ataHappen(g->disk, &g->ata, &g->kept, now);
		if (writes) g->cardDirty = true, g->cardAt = now;
	}
}

enum { ERR = 1, DRQ = 8, READY = 0x40, BUSY = 0x80 };

static void unlock(struct Gnet* g) {
	g->locked = 0;
	g->ata.status |= READY;
}

static void command(struct Gnet* g, uint8_t v, int64_t now) {
	struct Ata* a = &g->ata;
	if (g->log) fprintf(stderr, "gnet: card's command %02x at %02x%02x%02x%02x, %d%s\n", v, a->head, a->high, a->low, a->number, a->count & 0xFF, g->locked ? ", locked" : "");
	if (a->status & BUSY) return;
	g->takes = g->half = false;
	if (g->lock == BY_SECTOR && v == 0xFE) {
		a->status &= (uint8_t) ~(ERR | DRQ);
		a->count = 1;
	} else if (g->lock == BY_SECTOR && v == 0xFC) {
		g->takes = true;
		g->came = 0;
		a->status = (uint8_t) ((a->status & ~ERR) | DRQ);
	} else if (g->lock == BY_REGISTERS && v == 0x0F) {
		a->status &= (uint8_t) ~(ERR | DRQ);
		if (a->feature == g->key[0] && (a->count & 0xFF) == g->key[1] && a->number == g->key[2] && a->low == g->key[3] && a->high == g->key[4]) unlock(g);
	} else if (g->locked) {
		a->status = (uint8_t) ((a->status & ~DRQ) | ERR);
		a->error = 0;
	} else {
		a->arm = ataPlace(a) + (a->count != 1);  // (there's no arm to move)
		ataWrite(g->disk, a, &g->kept, ATA_STATUS, v, now);
	}
}

static void password(struct Gnet* g, uint8_t v) {
	g->sector[g->came++] = v;
	if (g->came < ATA_SECTOR) return;
	g->takes = false;
	g->came = 0;
	g->ata.status &= (uint8_t) ~DRQ;
	bool good = true;
	for (int i = 0; i < ATA_SECTOR; i++) good = good && g->sector[i] == (i >= 2 && i < 2 + KEY ? g->key[i - 2] : 0);
	if (good) unlock(g);
	else g->ata.status |= ERR, g->ata.error = 0;
}

static uint16_t cardRead(struct Gnet* g, int64_t now, unsigned at, bool byte) {
	uint8_t const hidden = g->locked ? READY : 0;
	cardRun(g, now);
	if (at == 14) return ataState(g->disk, &g->ata, now) & ~hidden;
	if (at >= 8) return 0xFFFF;
	if (at == ATA_STATUS) return ataRead(g->disk, &g->ata, &g->kept, at, now) & ~hidden;
	if (at || !byte) return ataRead(g->disk, &g->ata, &g->kept, at, now);
	// (a word by bytes is gone with its second: until then the card has more)
	g->half = !g->half;
	if (g->half) return (g->ata.status & (BUSY | DRQ)) == DRQ ? g->ata.buffer[g->ata.at] : 0xFF;
	return ataRead(g->disk, &g->ata, &g->kept, ATA_DATA, now) >> 8;
}

static void cardWrite(struct Gnet* g, int64_t now, unsigned at, uint16_t v, bool byte) {
	cardRun(g, now);
	if (at == 14) {
		ataControl(g->disk, &g->ata, (uint8_t) v, now);
	} else if (at == ATA_STATUS) {
		command(g, (uint8_t) v, now);
	} else if (at == ATA_DATA && g->takes) {
		password(g, (uint8_t) v);
		if (!byte && g->takes) password(g, (uint8_t) (v >> 8));
	} else if (at == ATA_DATA && byte) {
		if (g->half) ataWrite(g->disk, &g->ata, &g->kept, ATA_DATA, (uint16_t) (g->latch | v << 8), now);
		g->latch = (uint8_t) v;
		g->half = !g->half;
	} else if (at < 8) {
		ataWrite(g->disk, &g->ata, &g->kept, at, at ? v & 0xFF : v, now);
	}
}

// Its other memory, a byte in each word: what it says it is, its settings, and one kind's password
static uint16_t cardAbout(const struct Gnet* g, uint32_t at) {
	if (at < CIS) return g->cis[at];
	switch (at) {
	case 0x100: return g->option;
	case 0x101: return g->cardStatus;
	case 0x102: return 0x2E;
	case 0x201: if (g->lock == BY_MEMORY) return g->locked != 0; break;
	}
	return 0xFFFF;
}
static void cardSet(struct Gnet* g, uint32_t at, uint16_t v) {
	if (at == 0x100) g->option = v;
	else if (at == 0x101) g->cardStatus = v;
	else if (g->lock == BY_MEMORY && at >= 0x280 && at <= 0x288) {
		unsigned const n = at - 0x280;
		if ((uint8_t) v == (n < KEY ? g->key[n] : 0)) g->locked &= (uint16_t) ~(1u << n);
		else g->locked |= (uint16_t) (1u << n);
		if (!g->locked) unlock(g);
	} else if (g->log) {
		fprintf(stderr, "gnet: card's %x = %04x\n", at, v);
	}
}

// --- the bus

// The chip behind the window, -1 for none
static int chipAt(const struct Gnet* g, uint32_t at, uint32_t* o) {
	*o = at;
	if (g->bank & 1) return at < WAVES_SIZE ? WAVE0 + (int) (at / WAVE_SIZE) : -1;
	if (!(g->bank & 2)) return at < 0x200000 ? FIRM : at >= 0x300000 && at < 0x380000 ? SOUND : -1;
	return at >= 0x100000 && at < 0x200000 ? SOUND : at >= 0x200000 && at < 0x400000 ? FIRM : -1;
}

bool gnetOurs(uint32_t a) {
	return a < 0x1F800000 || a == 0x1FA30000 || (a >= 0x1FB00000 && a < 0x1FB10000) || a == 0x1FB40000 || a == 0x1FB60000 || a == 0x1FB70000;
}

uint16_t gnetRead(struct Gnet* g, int64_t now, uint32_t a, unsigned lanes) {
	if (a < 0x1F800000) {
		uint32_t const at = a & (WINDOW - 1);
		uint32_t o;
		int const n = chipAt(g, at, &o);
		if (n >= 0) return chipRead(&g->chips[n], now, n, o);
		if (g->bank == 2 && at < g->epromSize) return (uint16_t) (g->eprom[at] | g->eprom[at + 1] << 8);
		return g->bank == 0 && at >= 0x200000 && at < 0x300000 ? cardAbout(g, (at - 0x200000) >> 1) : 0xFFFF;
	}
	if (a >= 0x1FB00000 && a < 0x1FB10000) {
		bool const odd = lanes == 2;
		unsigned const at = (a & 0xFFFF) + odd;
		uint16_t const v = at == 0x3E0 ? g->index : at == 0x3E1 ? 0 : at < 16 ? cardRead(g, now, at, lanes != 3) : 0xFFFF;
		return odd ? (uint16_t) (v << 8) : v;
	}
	return a == 0x1FA30000 ? g->control3 : a == 0x1FB40000 ? g->control : a == 0x1FB70000 ? 2 : 0xFFFF;
}

void gnetWrite(struct Gnet* g, int64_t now, uint32_t a, uint16_t v, uint16_t mask) {
	if (a < 0x1F800000) {
		uint32_t const at = a & (WINDOW - 1);
		uint32_t o;
		int const n = chipAt(g, at, &o);
		if (n >= 0) chipWrite(g, n, o, v, now);
		else if (g->bank == 0 && at >= 0x200000 && at < 0x300000) cardSet(g, (at - 0x200000) >> 1, v);
	} else if (a >= 0x1FB00000 && a < 0x1FB10000) {
		bool const odd = mask == 0xFF00;
		unsigned const at = (a & 0xFFFF) + odd;
		if (odd) v >>= 8;
		if (at == 0x3E0) {
			g->index = (uint8_t) v;
			if (mask == 0xFFFF && g->index == 3 && !(v >> 8 & 0x40)) cardReset(g, now);
		} else if (at == 0x3E1) {
			if (g->index == 3 && !(v & 0x40)) cardReset(g, now);
		} else if (at < 16) {
			cardWrite(g, now, at, v, mask != 0xFFFF);
		}
	} else if (a == 0x1FA30000) {
		if (mask & 0xFF) g->control3 = (uint8_t) v;
	} else if (a == 0x1FB40000) {
		if (!(mask & 0xFF)) return;
		g->control = (uint8_t) v;
		g->bank = (uint8_t) ((v >> 2 & 1) | (g->jumper ? 2 : 0));
	} else if (a == 0x1FB60000) {
		g->control2 = v & mask;
	}
}

// --- starting it

struct ZnZoom* gnetZoom(struct Gnet* g, int64_t now) {
	return znzCreateFlash(now, g->chips[SOUND].data, SOUND_SIZE, g->chips[WAVE0].data, WAVES_SIZE);
}

void gnetReadable(struct Gnet* g) {
	for (int i = SOUND; i < CHIPS; i++) g->chips[i].mode = READS;
}

bool gnetBlank(const struct Gnet* g) {
	const uint8_t* const d = g->chips[WAVE0].data;
	return d[0] == 0xFF && !memcmp(d, d + 1, WAVES_SIZE - 1);
}

// The jumper has the board start from its EPROM, which writes a newer BIOS to the flash: it's closed until it has
static void setJumper(struct Gnet* g) {
	const struct ArcMemory* firm = arcMemory("firm");
	g->jumper = g->hasJumper && firm && !memcmp(g->chips[FIRM].data, firm->data, firm->size < FIRM_SIZE ? firm->size : FIRM_SIZE);
}
bool gnetWritten(const struct Gnet* g, int64_t now) {
	return g->jumper && g->flashDirty && now - g->flashAt > 3 * (int64_t) SECOND;
}

void gnetReset(struct Gnet* g, int64_t now) {
	for (int i = 0; i < CHIPS; i++) g->chips[i].mode = READS, g->chips[i].readyAt = 0;
	g->control = 0x10;
	g->control2 = g->control3 = g->index = 0;
	setJumper(g);
	g->bank = g->jumper ? 2 : 0;
	cardReset(g, now);
}

// What the card answers when it's asked who it is: its own words, which most images have, or a memory card's
static void identify(struct Gnet* g) {
	uint8_t own[ATA_SECTOR];
	uint16_t* const w = ataIdentity(g->disk);
	if (ataAbout(g->disk, "IDNT", own, sizeof own) == sizeof own) {
		for (int i = 0; i < 256; i++) w[i] = (uint16_t) (own[2 * i] | own[2 * i + 1] << 8);
		return;
	}
	w[0] = 0x848A;
	w[7] = w[61], w[8] = w[60];
	w[47] = 1, w[49] = w[51] = 0x200, w[52] = 0, w[53] = 3;
	for (int i = 62; i < 256; i++) w[i] = 0;
}

struct Gnet* gnetCreate(const char* card, int64_t now, bool exact, char* problem, size_t size) {
	static const struct { const char* end; enum Lock lock; } locks[] = { { "_t1", BY_MEMORY }, { "_t2", BY_SECTOR }, { "_cf", BY_REGISTERS } };
	const struct ArcMemory *firm = arcMemory("firm"), *eprom = arcMemory("eprom");
	struct Gnet* g = calloc(1, sizeof *g);
	if (!g) return NULL;
	g->log = getenv("PSX_ARCLOG") != NULL;
	g->exact = exact;
	g->memory = malloc(FIRM_SIZE + SOUND_SIZE + WAVES_SIZE);
	if (!g->memory || !(g->disk = ataOpen(card, SECOND, problem, size))) {
		gnetDestroy(g);
		return NULL;
	}
	memset(g->memory, 0xFF, FIRM_SIZE + SOUND_SIZE + WAVES_SIZE);
	if (firm && firm->size) memcpy(g->memory, firm->data, firm->size < FIRM_SIZE ? firm->size : FIRM_SIZE);
	g->chips[FIRM] = (struct Chip) { .data = g->memory, .size = FIRM_SIZE };
	g->chips[SOUND] = (struct Chip) { .data = g->memory + FIRM_SIZE, .size = SOUND_SIZE };
	for (int i = 0; i < 3; i++) g->chips[WAVE0 + i] = (struct Chip) { .data = g->memory + FIRM_SIZE + SOUND_SIZE + i * WAVE_SIZE, .size = WAVE_SIZE };
	if (eprom) g->eprom = eprom->data, g->epromSize = eprom->size;
	const char* const machine = arcGame.set->machine;
	for (int i = 0; i < 3; i++) if (strstr(machine, locks[i].end)) g->lock = locks[i].lock;
	if (!strcmp(machine, "mawasunda")) g->lock = BY_REGISTERS;
	for (int i = 0; i < arcInputs[arcGame.set->inputs].count; i++) {
		const struct ArcPort* const port = &arcPorts[arcInputs[arcGame.set->inputs].first + i];
		if (!strcmp(arcStrings[port->tag], "JP1") && port->count) g->hasJumper = arcFields[port->first].value & 1;
	}
	g->hasKey = ataAbout(g->disk, "KEY ", g->key, KEY) == KEY;
	memset(g->cis, 0xFF, CIS);
	if (!ataAbout(g->disk, "CIS ", g->cis, CIS) && g->log) fprintf(stderr, "gnet: the card doesn't say what it is\n");
	identify(g);
	gnetReset(g, now);
	return g;
}

void gnetDestroy(struct Gnet* g) {
	if (!g) return;
	ataClose(g->disk);
	free(g->memory);
	free(g);
}

// --- what's kept: the chips change only as a card is copied, so a state doesn't have what's in them

void gnetState(struct Gnet* g, struct SaveState* s, int64_t now) {
	for (int i = 0; i < CHIPS; i++) {
		STATE(s, g->chips[i].mode);
		STATE(s, g->chips[i].readyAt);
	}
	STATE(s, g->ata);
	STATE(s, g->kept);
	STATE(s, g->locked);
	STATE(s, g->option);
	STATE(s, g->cardStatus);
	STATE(s, g->control);
	STATE(s, g->control2);
	STATE(s, g->control3);
	STATE(s, g->index);
	STATE(s, g->bank);
	STATE(s, g->half);
	STATE(s, g->latch);
	STATE(s, g->came);
	STATE(s, g->sector);
	STATE(s, g->takes);
	if (!s->load || !s->data) return;
	STATE_BOOLS(&g->half, &g->takes);
	for (int i = 0; i < CHIPS; i++) {
		if (g->chips[i].mode > ERASES) g->chips[i].mode = READS;
		g->chips[i].readyAt = stateClamp(g->chips[i].readyAt, 0, now + SECOND);
	}
	ataLoaded(g->disk, &g->ata);
	ataKeptLoaded(&g->kept);
	if (g->ata.due != INT64_MAX) g->ata.due = stateClamp(g->ata.due, now - SECOND, now + SECOND);
	g->ata.turned = stateClamp(g->ata.turned, now - 60 * (int64_t) SECOND, now);
	g->bank &= 3;
	if (g->came >= ATA_SECTOR) g->came = 0;
}

struct Head {
	char magic[8], set[16];
};

static bool blank(const uint8_t* d) {
	return d[0] == 0xFF && !memcmp(d, d + 1, SECTOR - 1);
}

int64_t gnetFlashDirty(const struct Gnet* g, int64_t now) {
	return g->flashDirty ? now - g->flashAt + 1 : 0;
}
enum { SECTORS = (FIRM_SIZE + SOUND_SIZE + WAVES_SIZE) / SECTOR };
bool gnetSaveFlash(struct Gnet* g, const char* path) {
	struct Head h = { .magic = "GNETROM" };
	uint8_t map[SECTORS];
	snprintf(h.set, sizeof h.set, "%s", arcGame.set->name);
	for (int i = 0; i < SECTORS; i++) map[i] = !blank(g->memory + i * SECTOR);
	char beside[4096];
	FILE* f = arcFileBegin(path, beside, sizeof beside);
	if (!f) return false;
	bool good = fwrite(&h, sizeof h, 1, f) == 1 && fwrite(map, sizeof map, 1, f) == 1;
	for (int i = 0; i < SECTORS && good; i++) if (map[i]) good = fwrite(g->memory + i * SECTOR, SECTOR, 1, f) == 1;
	if (!arcFileFinish(f, good, beside, path)) return false;
	g->flashDirty = false;
	return true;
}
bool gnetLoadFlash(struct Gnet* g, const char* path) {
	struct Head h;
	uint8_t map[SECTORS];
	FILE* f = arqFopen(path, "rb");
	if (!f) return false;
	bool good = fread(&h, sizeof h, 1, f) == 1 && !strncmp(h.magic, "GNETROM", sizeof h.magic) && !strncmp(h.set, arcGame.set->name, sizeof h.set) && fread(map, sizeof map, 1, f) == 1;
	uint8_t* const read = good ? malloc(SECTORS * SECTOR) : NULL;
	good = read != NULL;
	if (good) memset(read, 0xFF, SECTORS * SECTOR);
	for (int i = 0; i < SECTORS && good; i++) if (map[i]) good = fread(read + i * SECTOR, SECTOR, 1, f) == 1;
	fclose(f);
	if (good) memcpy(g->memory, read, SECTORS * SECTOR);
	free(read);
	if (good) g->flashDirty = false;
	setJumper(g);
	g->bank = (uint8_t) ((g->bank & 1) | (g->jumper ? 2 : 0));
	return good;
}

int64_t gnetCardDirty(const struct Gnet* g, int64_t now) {
	return g->cardDirty ? now - g->cardAt + 1 : 0;
}
bool gnetSaveCard(struct Gnet* g, FILE* f) {
	struct AtaKept* k = &g->kept;
	bool const good = fwrite(&k->count, sizeof k->count, 1, f) == 1 && fwrite(k->numbers, sizeof *k->numbers, k->count, f) == k->count
		&& fwrite(k->data, sizeof *k->data, k->count, f) == k->count;
	if (good) g->cardDirty = false;
	return good;
}
bool gnetLoadCard(struct Gnet* g, FILE* f) {
	struct AtaKept* k = &g->kept;
	bool const good = fread(&k->count, sizeof k->count, 1, f) == 1 && k->count <= ATA_KEPT && fread(k->numbers, sizeof *k->numbers, k->count, f) == k->count
		&& fread(k->data, sizeof *k->data, k->count, f) == k->count;
	if (!good) memset(k, 0, sizeof *k);
	g->cardDirty = false;
	return good;
}

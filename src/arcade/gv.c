/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/gv.h"

#include "arcade/files.h"
#include "arcade/flash.h"
#include "arcade/namco.h"
#include "arcade/scsi.h"
#include "arcade/sets.h"
#include "arcade/sys573.h"
#include "psx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// The memory map and what's wired to its ports are as MAME's konami/konamigv.cpp notes them.

enum { SECOND = 33868800, DRIVE = 4, WORDS = 64, FLASH = 0x80000, BANK = 0x200000, BANKS = 4 };
enum Kind { PLAIN, BOWLS, POOL, SHOOTS, SENSES };  // what a game adds

struct Eeprom {              // a 93C46, by words
	uint16_t data[WORDS];
	uint32_t shift;
	uint8_t bits;            // how many of a command have come, from its start bit on
	bool select, clock, in, out, writable;
	uint8_t giving;          // bits left to read out
	uint16_t word;
};
struct Ball {                // a uPD4701
	uint16_t x, y, heldX, heldY;
};
struct Bank {                // one of four chips of 2 MB and 8 bits that take AMD's commands
	uint8_t mode, step;
};
struct Sensors {
	int64_t beatAt, pulseAt, printsUntil;
	uint16_t check;          // the ring that the game asks a device's name of
	uint8_t shift, count, chosen, value;
	uint16_t data;
	bool clock, beat, checkClock, print;
	uint8_t bit, byte, sent[6];
};
struct Gv {
	struct Scsi scsi;
	struct ScsiLink link;
	struct Eeprom eeprom;
	struct Flash flash;
	struct Bank banks[BANKS];
	uint32_t address;        // the banks'
	struct Ball balls[2];
	bool ballsHeld, ballsReset;
	uint16_t aim[2][2];
	uint8_t sensed[2];
	struct Sensors sensors;
	uint32_t held[4];
	// Not in the state:
	enum Kind kind;
	uint8_t* memory;         // the flash's
	uint32_t size;
	int64_t dirtyAt, flashAt;
	bool dirty, flashDirty, log;
};

// --- the EEPROM

static bool eepromLines(struct Eeprom* e, bool in, bool select, bool clock) {
	bool changed = false;
	if (!select) {
		e->bits = e->giving = 0;
		e->shift = 0;
		e->out = true;  // (never busy)
	} else if (clock && !e->clock) {
		if (e->giving) {
			e->out = e->word >> --e->giving & 1;
			if (!e->giving) {  // (on to the next word while it's clocked)
				e->shift = (e->shift + 1) & (WORDS - 1);
				e->word = e->data[e->shift];
				e->giving = 16;
			}
		} else if (e->bits || in) {
			e->shift = e->shift << 1 | in;
			e->bits++;
			unsigned const op = e->bits >= 9 ? e->shift >> (e->bits - 3) & 3 : 0, at = e->bits >= 9 ? e->shift >> (e->bits - 9) & 63 : 0;
			bool const all = op == 0 && at >> 4 == 1;
			if (e->bits == 9 && op == 2) {
				e->shift = at;
				e->word = e->data[at];
				e->giving = 16;
				e->out = false;
			} else if (e->bits == 9 && op == 3) {
				if (e->writable) e->data[at] = 0xFFFF, changed = true;
				e->bits = 0, e->shift = 0;
			} else if (e->bits == 9 && op == 0 && !all) {
				if (at >> 4 == 2 && e->writable) memset(e->data, 0xFF, sizeof e->data), changed = true;
				if (at >> 4 == 3) e->writable = true;
				if (at >> 4 == 0) e->writable = false;
				e->bits = 0, e->shift = 0;
			} else if (e->bits == 25) {  // (a word to write, or to write everywhere)
				for (int i = 0; i < WORDS && e->writable; i++) if (all || i == (int) at) e->data[i] = (uint16_t) e->shift, changed = true;
				e->bits = 0, e->shift = 0;
			}
		}
	}
	e->select = select, e->clock = clock, e->in = in;
	return changed;
}

// --- the bowling game's flash

enum { BANK_READS, BANK_NAMES, BANK_PROGRAMS };

static uint8_t bankRead(const struct Gv* s, int n, uint32_t at) {
	if (s->banks[n].mode == BANK_NAMES) return at & 1 ? 0xAD : 0x04;
	return s->memory[n * BANK + at];
}
static void bankWrite(struct Psx* p, int n, uint32_t at, uint8_t v) {
	struct Gv* s = p->gv;
	struct Bank* b = &s->banks[n];
	uint8_t* const data = s->memory + n * BANK;
	if (b->mode == BANK_PROGRAMS) {
		data[at] &= v;
		b->mode = BANK_READS, b->step = 0;
	} else if (v == 0xF0) {
		b->mode = BANK_READS, b->step = 0;
		return;
	} else if ((b->step == 0 || b->step == 3) && v == 0xAA) {
		b->step++;
		return;
	} else if ((b->step == 1 || b->step == 4) && v == 0x55) {
		b->step++;
		return;
	} else if (b->step == 2) {
		b->step = v == 0x80 ? 3 : 0;
		if (v == 0x90) b->mode = BANK_NAMES;
		if (v == 0xA0) b->mode = BANK_PROGRAMS;
		return;
	} else if (b->step == 5) {
		b->step = 0;
		if (v == 0x10) memset(data, 0xFF, BANK);
		else if (v == 0x30) memset(data + (at & ~0xFFFFu), 0xFF, 0x10000);
	} else {
		b->step = 0;
		return;
	}
	s->flashDirty = true, s->flashAt = p->cycles;
}

static uint16_t banksRead(struct Gv* s, unsigned reg) {
	if (reg == 4) s->address |= 1;
	if (reg) return 0;
	uint32_t const at = s->address & (BANK - 1);
	int const n = s->address & BANK ? 2 : 0;
	s->address = (s->address + 1) & 0xFFFFFF;
	return (uint16_t) (bankRead(s, n, at) | bankRead(s, n + 1, at) << 8);
}
static void banksWrite(struct Psx* p, unsigned reg, uint16_t v) {
	struct Gv* s = p->gv;
	uint32_t const at = s->address & (BANK - 1);
	int const n = s->address & BANK ? 2 : 0;
	switch (reg) {
	case 0:
		bankWrite(p, n, at, (uint8_t) v);
		bankWrite(p, n + 1, at, (uint8_t) (v >> 8));
		return;
	case 1: s->address = (uint32_t) v << 1; return;
	case 2: s->address = (s->address & 0xFF00FF) | (uint32_t) v << 8; return;
	case 3: s->address = (s->address & 0x00FFFF) | (uint32_t) v << 15; return;
	}
}

// --- the trackballs

static uint8_t ballRead(const struct Gv* s, int n, unsigned at) {
	const struct Ball* b = &s->balls[n];
	uint16_t const v = (s->ballsHeld ? (at & 2 ? b->heldY : b->heldX) : at & 2 ? b->y : b->x) & 0xFFF;
	return (uint8_t) (at & 1 ? v >> 8 : v);
}
static void ballsZero(struct Gv* s) {
	for (int n = 0; n < 2; n++) s->balls[n].x = s->balls[n].y = 0;
}
void gvRoll(struct Psx* p, int player, int x, int y) {
	struct Gv* s = p->gv;
	if (s->ballsReset || (s->kind != BOWLS && s->kind != POOL)) return;
	struct Ball* b = &s->balls[player & 1];
	b->x = (uint16_t) (b->x + (s->kind == BOWLS ? -x : x));
	b->y = (uint16_t) (b->y + y);
}

// --- the sensors, and the printer beside them

static void sensorsRun(struct Psx* p) {
	struct Gv* s = p->gv;
	struct Sensors* t = &s->sensors;
	while (s->kind == SENSES && p->cycles >= t->beatAt) {
		if (s->sensed[0]) t->beat = true;
		t->beatAt += s->sensed[0] ? 60 * (int64_t) SECOND / s->sensed[0] : SECOND / 10;
	}
}

static uint16_t sensorsRead(struct Psx* p) {
	struct Gv* s = p->gv;
	struct Sensors* t = &s->sensors;
	sensorsRun(p);
	uint16_t v = t->beat ? 0 : 4;
	t->beat = false;
	if (t->chosen) v |= (uint16_t) ((t->data >> 8 & 1) << 3);
	if (p->cycles < t->printsUntil) v |= 0x40;
	return v;
}

static void printerBit(struct Psx* p, bool line) {
	struct Sensors* t = &p->gv->sensors;
	if (line == t->print) return;
	t->print = line;
	if (line) {
		t->pulseAt = p->cycles;
		return;
	}
	// (how long the line was high: a start, a one or a zero)
	int64_t const ticks = (p->cycles - t->pulseAt) / 8;
	if (ticks >= 9000) {
		t->bit = 0;
		return;
	}
	if (!t->bit) t->sent[t->byte] = 0;
	t->sent[t->byte] |= (uint8_t) ((ticks >= 4000 && ticks <= 5600) << t->bit);
	if (++t->bit < (t->byte & 1 ? 8 : 7)) return;
	t->bit = 0;
	if (++t->byte < 6) return;
	t->byte = 0;
	bool const thrice = t->sent[0] == t->sent[2] && t->sent[0] == t->sent[4] && t->sent[1] == 0xF9 && t->sent[3] == 0xF9 && t->sent[5] == 0xF9;
	if (p->gv->log) fprintf(stderr, "gv: printer %02x%s\n", t->sent[0], thrice ? "" : " (broken)");
	if (thrice && t->sent[0] == 0x11) t->printsUntil = p->cycles + SECOND;
}

static void sensorsWrite(struct Psx* p, uint16_t v) {
	struct Gv* s = p->gv;
	struct Sensors* t = &s->sensors;
	bool const clock = v >> 5 & 1;
	printerBit(p, v & 1);
	if (v & 2) {
		t->data = 0;
		t->chosen = t->shift = t->count = 0;
	} else if (clock && !t->clock) {
		if (t->count < 5) {
			t->shift = (uint8_t) (t->shift << 1 | (v >> 4 & 1));
			if (t->count == 4) t->chosen = t->shift, t->data = t->shift == 0x1A ? s->sensed[1] : 0;
		} else if (t->count >= 6) {
			t->data = (uint16_t) (t->data << 1);
		}
		if (t->count < 32) t->count++;
	}
	t->clock = clock;
}

void gvAnalog(struct Psx* p, int channel, uint8_t value) {
	p->gv->sensed[channel & 1] = value;
}

// --- the bus

void gvDmaPump(struct Psx* p) {
	scsiPump(p, &p->gv->scsi, &p->gv->link);
}
void gvRun(struct Psx* p) {
	scsiRun(&p->gv->scsi, p->cycles);
	gvDmaPump(p);
}

static uint16_t serialRead(unsigned reg) {  // an MB89371 with nothing on either line
	return reg == 2 ? 0x85 : 0;             // (ready to send, and done; DSR)
}

uint16_t gvRead(struct Psx* p, uint32_t a) {
	struct Gv* s = p->gv;
	a &= 0x1FFFFFFF;
	uint32_t const at = a & 0xFFFF;
	unsigned const high = a & 2 ? 16 : 0;
	if (a < 0x1F000020) {
		uint16_t const v = scsiRead(&s->scsi, p->cycles, at >> 1 & 15);
		gvDmaPump(p);
		return v;
	}
	if (s->flash.data && a >= 0x1F380000 && a < 0x1F400000) return flashRead(&s->flash, p->cycles, a - 0x1F380000);
	switch (a & ~3u) {
	case 0x1F100000: {
		uint32_t const v = namcoPort("P1", 0xFFFFFFFF, s->held, 0);
		return (uint16_t) (((v & ~0x2000u) | (uint32_t) s->eeprom.out << 13) >> high);
	}
	case 0x1F100004: {
		uint32_t const v = namcoPort("P2", 0xFFFFFFFF, s->held, 0);
		return (uint16_t) ((s->kind == SENSES ? (v & ~0x400u) | (uint32_t) (s->sensors.check >> 15) << 10 : v) >> high);
	}
	case 0x1F100008: return (uint16_t) (namcoPort("P3_P4", 0xFFFFFFFF, s->held, 0) >> high);
	}
	if (a >= 0x1F680000 && a < 0x1F680010) return serialRead(at >> 1 & 3);
	switch (s->kind) {
	case PLAIN: break;
	case BOWLS:
		if (a >= 0x1F680080 && a < 0x1F680090) return banksRead(s, at >> 1 & 7);
		if (a >= 0x1F6800C0 && a < 0x1F6800C8) return (uint16_t) (ballRead(s, 0, at >> 1 & 3) << 8);
		if (a == 0x1F6800C8) {
			ballsZero(s);
			return 0xFFFF;
		}
		break;
	case POOL:
		if (a >= 0x1F680080 && a < 0x1F680088) return (uint16_t) (ballRead(s, 0, at >> 1 & 3) << 8 | ballRead(s, 1, at >> 1 & 3));
		break;
	case SHOOTS:
		if (a == 0x1F680080 || a == 0x1F680090 || a == 0x1F6800A0 || a == 0x1F6800B0) return s->aim[at >> 5 & 1][at >> 4 & 1];
		if (a == 0x1F6800C0) return (uint16_t) namcoPort("BUTTONS", 0xFFFF, s->held, 0);
		break;
	case SENSES:
		if (a == 0x1F680080) return sensorsRead(p);
		break;
	}
	if (s->log) fprintf(stderr, "gv: read %08x at %08x\n", a, p->cpu.pc);
	return 0;
}

void gvWrite(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask) {
	struct Gv* s = p->gv;
	a &= 0x1FFFFFFF;
	uint32_t const at = a & 0xFFFF;
	if (a < 0x1F000020) {
		if (!(mask & 0xFF)) return;
		scsiWrite(&s->scsi, p->cycles, at >> 1 & 15, (uint8_t) v);
		gvDmaPump(p);
		return;
	}
	if (s->flash.data && a >= 0x1F380000 && a < 0x1F400000) {
		if (flashWrite(&s->flash, p->cycles, a - 0x1F380000, v, p->mode == MODE_EXACT)) s->flashDirty = true, s->flashAt = p->cycles;
		else if (s->log && s->flash.mode) fprintf(stderr, "gv: flash command %02x at %x\n", v, a - 0x1F380000);
		return;
	}
	if (a == 0x1F180000) {
		if (!(mask & 0xFF)) return;
		if (eepromLines(&s->eeprom, v & 1, v >> 1 & 1, v >> 2 & 1)) s->dirty = true, s->dirtyAt = p->cycles;
		bool const clock = v >> 4 & 1;
		if (clock && !s->sensors.checkClock) s->sensors.check = (uint16_t) (s->sensors.check << 1 | s->sensors.check >> 15);
		s->sensors.checkClock = clock;
		return;
	}
	if ((a & ~3u) == 0x1F780000 || (a & ~3u) == 0x1F6800E0 || a == 0x1F180002) return;  // a watchdog, or lamps
	if (s->kind == BOWLS && a >= 0x1F680080 && a < 0x1F680090) {
		banksWrite(p, at >> 1 & 7, v);
		return;
	}
	if (s->kind == POOL && a == 0x1F680088) {
		bool const held = !(v >> 1 & 1);
		if (held && !s->ballsHeld) for (int n = 0; n < 2; n++) s->balls[n].heldX = s->balls[n].x, s->balls[n].heldY = s->balls[n].y;
		s->ballsHeld = held;
		s->ballsReset = !(v & 1);
		if (s->ballsReset) ballsZero(s);
		return;
	}
	if (s->kind == SENSES && a == 0x1F680090) {
		sensorsWrite(p, v);
		return;
	}
	if (s->log) fprintf(stderr, "gv: write %08x = %04x (%04x) at %08x\n", a, v, mask, p->cpu.pc);
}

void gvAudio(struct Psx* p, int16_t* samples, int n) {
	// (its amplifier has the SPU's sides the other way round, a little quieter than the disc)
	for (int i = 0; i < n; i++) {
		int16_t const left = samples[2 * i];
		samples[2 * i] = (int16_t) (samples[2 * i + 1] * 3 / 4);
		samples[2 * i + 1] = (int16_t) (left * 3 / 4);
	}
	atapiAudio(&p->gv->scsi.drive, samples, n);
}
void gvInput(struct Psx* p, int player, uint32_t held) {
	p->gv->held[player & 3] = held;
	if (!player) sensorsRun(p);
}
bool gvHasGuns(const struct Psx* p) {
	return p->gv->kind == SHOOTS;
}
void gvGun(struct Psx* p, int player, float x, float y) {
	uint16_t* const aim = p->gv->aim[player & 1];
	if (x < 0 || y < 0) {  // (beside the screen)
		aim[0] = aim[1] = 0;
		return;
	}
	aim[0] = (uint16_t) (0x4C + x * (0x1BB - 0x4C) + 0.5f);
	aim[1] = (uint16_t) (y * 0xEF + 0.5f);
}

// --- starting it, and what's kept

static uint16_t deviceName(void) {
	return !strcmp(arcGame.set->init, "tmoshs_init") ? 0xF073 : !strcmp(arcGame.set->init, "tmoshsp_init") ? 0xF0BA : 0;
}

void gvReset(struct Psx* p) {
	struct Gv* s = p->gv;
	scsiReset(&s->scsi);
	atapiReset(&s->scsi.drive);
	memset(&s->link, 0, sizeof s->link);
	s->eeprom.select = s->eeprom.clock = s->eeprom.writable = false;
	s->eeprom.bits = s->eeprom.giving = 0;
	s->eeprom.out = true;
	flashReset(&s->flash);
	memset(s->banks, 0, sizeof s->banks);
	s->address = 0;
	memset(s->balls, 0, sizeof s->balls);
	s->ballsHeld = s->ballsReset = false;
	memset(&s->sensors, 0, sizeof s->sensors);
	s->sensors.check = deviceName();
	s->sensors.beatAt = p->cycles;
}

bool gvStart(struct Psx* p, char* problem, size_t size) {
	const struct ArcMemory *program = arcMemory("maincpu:rom"), *settings = arcMemory("eeprom"), *flash = arcMemory("flash");
	if (!program || program->size != BIOS_SIZE) {
		snprintf(problem, size, "the board's BIOS isn't there");
		return false;
	}
	if (arcGame.discCount < 1) {
		snprintf(problem, size, "it needs its disc");
		return false;
	}
	struct Gv* s = calloc(1, sizeof *s);
	if (!s) return false;
	const char* const machine = arcGame.set->machine;
	s->kind = !strcmp(machine, "simpbowl") ? BOWLS : !strcmp(machine, "btchamp") ? POOL : !strcmp(machine, "kdeadeye") ? SHOOTS : !strcmp(machine, "tmosh") ? SENSES : PLAIN;
	s->size = s->kind == BOWLS ? BANKS * BANK : s->kind == POOL || s->kind == SHOOTS ? FLASH : 0;
	if (s->size) s->memory = malloc(s->size);
	struct Disc* disc = !s->size || s->memory ? discOpen(arcGame.discs[0]) : NULL;
	if (!disc) {
		snprintf(problem, size, "its disc image can't be read");
		free(s->memory);
		free(s);
		return false;
	}
	if (s->size) memset(s->memory, 0xFF, s->size);
	if (s->size == FLASH) {
		s->flash = (struct Flash) { .data = s->memory, .size = FLASH, .maker = 0xB0, .device = 0xED };
		if (flash) for (uint32_t i = 0; i + 1 < flash->size && i < FLASH; i += 2) s->memory[i] = flash->data[i + 1], s->memory[i + 1] = flash->data[i];
	}
	for (uint32_t i = 0; i < WORDS; i++) s->eeprom.data[i] = settings && settings->size >= 2 * WORDS ? (uint16_t) (settings->data[2 * i] << 8 | settings->data[2 * i + 1]) : 0xFFFF;
	p->gv = s;
	p->board = true;
	scsiInit(&s->scsi, disc, DRIVE);
	s->log = s->scsi.log = getenv("PSX_ARCLOG") != NULL;
	s->sensed[0] = 80;
	s->aim[0][0] = s->aim[1][0] = 0x100, s->aim[0][1] = s->aim[1][1] = 0x77;
	gvReset(p);
	spuSetBoard(p);
	memcpy(p->bios, program->data, BIOS_SIZE);
	return true;
}
void gvStop(struct Psx* p) {
	if (!p->gv) return;
	spuSetBoard(NULL);
	discClose(p->gv->scsi.drive.disc);
	free(p->gv->memory);
	free(p->gv);
	p->gv = NULL;
	p->board = false;
}

void gvState(struct Psx* p, struct SaveState* s) {
	struct Gv* b = p->gv;
	scsiState(&b->scsi, s, p->cycles);
	STATE(s, b->link);
	STATE(s, b->eeprom);
	STATE(s, b->flash.mode);
	STATE(s, b->flash.readyAt);
	STATE(s, b->banks);
	STATE(s, b->address);
	STATE(s, b->balls);
	STATE(s, b->ballsHeld);
	STATE(s, b->ballsReset);
	STATE(s, b->aim);
	STATE(s, b->sensed);
	STATE(s, b->sensors);
	if (!s->load || !s->data) return;
	struct Eeprom* e = &b->eeprom;
	struct Sensors* t = &b->sensors;
	STATE_BOOLS(&b->link.irq, &e->select, &e->clock, &e->in, &e->out, &e->writable, &b->ballsHeld, &b->ballsReset, &t->clock, &t->beat, &t->checkClock, &t->print);
	b->link.parts &= 3;
	if (e->bits > 24) e->bits = 0;
	if (e->giving > 16) e->giving = 0;
	if (e->giving) e->shift &= WORDS - 1;
	flashLoaded(&b->flash, p->cycles);
	for (int i = 0; i < BANKS; i++) {
		if (b->banks[i].mode > BANK_PROGRAMS) b->banks[i].mode = BANK_READS;
		if (b->banks[i].step > 5) b->banks[i].step = 0;
	}
	b->address &= 0xFFFFFF;
	if (b->kind == SENSES) t->beatAt = stateClamp(t->beatAt, p->cycles - SECOND, p->cycles + 60 * (int64_t) SECOND);
	t->pulseAt = stateClamp(t->pulseAt, 0, p->cycles);
	t->printsUntil = stateClamp(t->printsUntil, 0, p->cycles + SECOND);
	if (t->bit > 7) t->bit = 0;
	if (t->byte > 5) t->byte = 0;
	b->dirty = true, b->dirtyAt = p->cycles;
}

// What's kept of either: a line that says whose it is, and the bytes
static bool keep(const char* path, const char* magic, const void* data, size_t size) {
	char head[32] = "", beside[4096];
	snprintf(head, sizeof head, "%s %s", magic, arcGame.set->name);
	FILE* f = arcFileBegin(path, beside, sizeof beside);
	return f && arcFileFinish(f, fwrite(head, sizeof head, 1, f) == 1 && fwrite(data, size, 1, f) == 1, beside, path);
}
static bool bring(const char* path, const char* magic, void* data, size_t size) {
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

int64_t gvSettingsDirty(const struct Psx* p) {
	return p->gv->dirty ? p->cycles - p->gv->dirtyAt + 1 : 0;
}
bool gvSaveSettings(struct Psx* p, const char* path) {
	if (!keep(path, "GVEEPROM", p->gv->eeprom.data, sizeof p->gv->eeprom.data)) return false;
	p->gv->dirty = false;
	return true;
}
bool gvLoadSettings(struct Psx* p, const char* path) {
	if (!bring(path, "GVEEPROM", p->gv->eeprom.data, sizeof p->gv->eeprom.data)) return false;
	p->gv->dirty = false;
	return true;
}
int64_t gvFlashDirty(const struct Psx* p) {
	return p->gv->flashDirty ? p->cycles - p->gv->flashAt + 1 : 0;
}
bool gvSaveFlash(struct Psx* p, const char* path) {
	if (!p->gv->size || !keep(path, "GVFLASH", p->gv->memory, p->gv->size)) return false;
	p->gv->flashDirty = false;
	return true;
}
bool gvLoadFlash(struct Psx* p, const char* path) {
	if (!p->gv->size || !bring(path, "GVFLASH", p->gv->memory, p->gv->size)) return false;
	p->gv->flashDirty = false;
	return true;
}

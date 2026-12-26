/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/twinkle.h"

#include "arcade/files.h"
#include "arcade/scsi.h"
#include "arcade/sets.h"
#include "arcade/sys573.h"
#include "arcade/twsound.h"
#include "arcade/x76.h"
#include "psx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// The memory map and what's wired to its ports are as MAME's konami/twinkle.cpp notes them.

enum { WATCHDOG = 12 * 3386880, DRIVE = 4, XRAM = 4096, I2C = 256 };

struct Serial {              // a 16550's, as far as its programs ask, with the film's player on it
	uint8_t reg[8], divisor[2];
	uint8_t command[11], answer[11], at;  // (11 of them: nothing to say)
	int64_t sayAt;
	uint8_t in;
	bool has;
	uint8_t player, chapter;  // its number on the line; the film's
	bool on, irq;
	int64_t sentAt;           // when the CPU's own port is done with a byte, or 0
	uint8_t playing;          // 0 stopped, 1 plays, 2 pauses
};
struct I2c {                 // the later sets' security chip, 256 bytes with no lock
	uint8_t data[I2C];
	bool sda, scl, out;
	uint8_t phase, bit, shift, at;
};
struct Twinkle {
	struct Scsi scsi;
	struct TwSound* sound;
	bool irq;
	struct X76 x76;
	struct I2c i2c;
	bool hasX76, line;       // the player is on the CPU's own port
	uint8_t security;        // the lines to it
	uint8_t clock[64], clockAt, xram[XRAM], page;
	int64_t clockBase, clockFrom, clockOff;
	int64_t dirtyAt;
	bool dirty;
	uint8_t port;            // of its input and output chip
	uint8_t tables[2];
	uint32_t held[4];
	int64_t fedAt;
	uint32_t part;           // a DMA's word under way
	uint8_t parts;
	struct Serial serial;
	uint8_t superIo, superIndex, superKeys;
	bool log;
};

// --- the security chip of the later sets (a 24C02)

enum { I2C_IDLE, I2C_DEVICE, I2C_ADDRESS, I2C_WRITE, I2C_READ };

static void i2cLines(struct I2c* c, bool sda, bool scl) {
	if (c->scl && scl && sda != c->sda) {  // a start or a stop
		c->phase = sda ? I2C_IDLE : I2C_DEVICE;
		c->bit = 0;
		c->out = true;
	} else if (!c->scl && scl) {
		if (c->phase != I2C_IDLE && c->phase != I2C_READ && c->bit < 8) c->shift = (uint8_t) (c->shift << 1 | sda);
		if (c->phase == I2C_READ && c->bit == 8 && sda) c->phase = I2C_IDLE;  // (not acknowledged: that was the last)
		if (c->phase != I2C_IDLE) c->bit++;
	} else if (c->scl && !scl && c->phase != I2C_IDLE) {
		if (c->bit == 9) {
			c->bit = 0;
			if (c->phase == I2C_DEVICE) c->phase = c->shift & 1 ? I2C_READ : I2C_ADDRESS;
			else if (c->phase == I2C_ADDRESS) c->phase = I2C_WRITE;
			c->out = true;
		} else if (c->bit == 8 && c->phase != I2C_READ) {
			if (c->phase == I2C_DEVICE && (c->shift & 0xF0) != 0xA0) {
				c->phase = I2C_IDLE;
				c->out = true;
			} else {
				if (c->phase == I2C_ADDRESS) c->at = c->shift;
				if (c->phase == I2C_WRITE) c->data[c->at] = c->shift, c->at = (uint8_t) ((c->at & 0xF8) | ((c->at + 1) & 7));
				c->out = false;
			}
		}
		if (c->phase == I2C_READ) {
			if (!c->bit) c->shift = c->data[c->at++];
			c->out = c->bit >= 8 || c->shift >> (7 - c->bit) & 1;
		}
	}
	c->sda = sda, c->scl = scl;
}

// --- the film's player, a JVC on 9600 baud: 11 bytes to it, and 11 back

enum { SPOKEN = 11, BYTE_TIME = CPU_HZ / 872, THINK_TIME = CPU_HZ / 10 };

static uint8_t sumOf(const uint8_t* b) {
	int sum = 0x80;
	for (int i = 0; i < 10; i++) sum -= b[i] & 0x7F;
	return (uint8_t) (sum & 0x7F);
}

static void told(struct Psx* p, struct Serial* s, uint8_t v) {
	memmove(s->command, s->command + 1, 10);
	s->command[10] = v;
	const uint8_t* c = s->command;
	if (c[0] != 0xFF || c[1] != 0xFF || c[10] != sumOf(c)) return;
	static const uint8_t version[6] = { 0, 1, 3, 0, 3, 1 }, abilities[6] = { 3, 12, 127, 127, 127, 127 };
	uint8_t reply[6] = { 0x7F, 0x7F, 0x7F, 0x7F, 0x7F, 0x7F };
	bool good = true;
	unsigned const what = (unsigned) c[3] << 16 | (unsigned) c[4] << 8 | c[5];
	int chapter = -1;
	if (what == 0x0C436D) s->playing = 2;
	else if (what == 0x0C4375) {
		good = s->playing || s->chapter;
		if (good) s->playing = 1;
	} else if (what == 0x0C4460) s->playing = 0;
	else if (what == 0x0C5020) chapter = c[6] % 10 * 10 + c[7] % 10;
	else if (what == 0x0C5061) chapter = s->playing != 1 && s->chapter == 1 ? 1 : s->chapter - 1;
	else if (what == 0x0C5073) chapter = s->chapter + 1;
	else if (what == 0x3E4060 || what == 0x3E4070) {
		good = s->on != (what == 0x3E4070);
		s->on = what == 0x3E4070;
	} else if (what == 0x3E4E20) memset(reply, 0, 6), reply[0] = s->on, reply[1] = 0x20;
	else if (what >> 8 == 0x7C41) {
		good = c[5] && c[5] < 64;
		if (good) s->player = c[5];
	} else if (what == 0x7C4500) memcpy(reply, version, 6);
	else if (what == 0x7C4820) memset(reply, 0, 6), reply[0] = 0x20;
	else if (what == 0x7C4900) memcpy(reply, abilities, 6);
	else if (what == 0x7C4C00) memcpy(reply, "DVD PL", 6);
	else if (what == 0x7C4D00) memcpy(reply, "AYER", 4);
	else if (what == 0x7C4E20) memset(reply, 0, 6), reply[0] = 1;
	else return;
	if (chapter >= 0) {
		good = chapter > 0 && chapter < 100;
		if (good) {
			s->chapter = (uint8_t) chapter;
			if (s->playing != 2) s->playing = 1;
		}
	}
	s->answer[0] = 0xFC, s->answer[1] = 0xFF, s->answer[2] = s->player, s->answer[3] = good ? 3 : 5;
	memcpy(s->answer + 4, reply, 6);
	s->answer[10] = sumOf(s->answer);
	s->at = 0;
	s->sayAt = p->cycles + THINK_TIME;
}

static void hear(struct Psx* p, struct Serial* s) {
	if (s->at >= SPOKEN || p->cycles < s->sayAt || s->has) return;
	s->in = s->answer[s->at++];
	s->has = true;
	s->sayAt = p->cycles + BYTE_TIME;
}

static uint8_t serialRead(struct Psx* p, struct Serial* s, int reg) {
	hear(p, s);
	if (reg < 2 && s->reg[3] & 0x80) return s->divisor[reg];
	switch (reg) {
	case 0: s->has = false; return s->in;
	case 2: return 1;  // (no interrupt)
	case 5: return (uint8_t) (0x60 | s->has);
	case 6: return 0xB0;
	}
	return s->reg[reg];
}
static void serialWrite(struct Psx* p, struct Serial* s, int reg, uint8_t v) {
	if (reg < 2 && s->reg[3] & 0x80) {
		s->divisor[reg] = v;
		return;
	}
	if (!reg) told(p, s, v);
	else s->reg[reg] = v;
}

bool twinkleHasLine(const struct Psx* p) {
	return p->twinkle->line;
}
static void lineRun(struct Psx* p) {
	struct Serial* s = &p->twinkle->serial;
	uint16_t const control = p->sio.sio1[1];
	bool rings = false;
	if (s->sentAt && p->cycles >= s->sentAt) {
		s->sentAt = 0;
		rings = control & 0x400;
	}
	bool const had = s->has;
	hear(p, s);
	if (s->has && !had && control & 0x800) rings = true;
	if (rings && !s->irq) {
		s->irq = true;
		psxIrq(p, IRQ_SIO1);
	}
	if (s->sentAt) psxSchedule(p, s->sentAt);
	if (s->at < SPOKEN && !s->has) psxSchedule(p, s->sayAt);
}
uint16_t twinkleLineRead(struct Psx* p, unsigned reg) {
	struct Serial* s = &p->twinkle->serial;
	lineRun(p);
	uint8_t const v = s->in;
	switch (reg) {
	case 0:
		s->has = false;
		lineRun(p);
		return v;
	case 4: return (uint16_t) (0x180 | (s->sentAt ? 0 : 5) | s->has << 1 | s->irq << 9);
	case 8: case 10: return p->sio.sio1[(reg - 8) / 2];
	case 14: return p->sio.sio1[2];
	}
	return 0;
}
void twinkleLineWrite(struct Psx* p, unsigned reg, uint16_t v) {
	struct Serial* s = &p->twinkle->serial;
	lineRun(p);
	if (!reg) {
		told(p, s, (uint8_t) v);
		s->sentAt = p->cycles + BYTE_TIME;
	} else if (reg == 8) p->sio.sio1[0] = v;
	else if (reg == 10) {
		p->sio.sio1[1] = v & 0xFFAF;
		if (v & 0x50) s->irq = false;
		if (v & 0x40) s->has = false, s->sentAt = 0;
	} else if (reg == 14) p->sio.sio1[2] = v;
	lineRun(p);
}

// The super I/O chip: of what's in it, its second serial port, and its settings' lock
static uint8_t superRead(struct Psx* p, unsigned port) {
	struct Twinkle* s = p->twinkle;
	if (port >= 0x2F8 && port < 0x300) return serialRead(p, &s->serial, (int) port - 0x2F8);
	return port == 0x3FD ? 0x60 : port == 0x3FE ? 0xB0 : 0;
}
static void superWrite(struct Psx* p, unsigned port, uint8_t v) {
	struct Twinkle* s = p->twinkle;
	if (port >= 0x2F8 && port < 0x300) serialWrite(p, &s->serial, (int) port - 0x2F8, v);
}

// --- its clock and what the battery keeps (an RTC-65271)

static void clockShows(struct Psx* p) {
	struct Twinkle* s = p->twinkle;
	if (s->clock[11] & 0x80) return;  // (it's being set)
	time_t const now = (time_t) (s->clockBase + (p->cycles - s->clockFrom) / CPU_HZ);
	struct tm t;
	if (!gmtime_r(&now, &t)) return;
	int const v[10] = { t.tm_sec, -1, t.tm_min, -1, t.tm_hour, -1, t.tm_wday + 1, t.tm_mday, t.tm_mon + 1, t.tm_year % 100 };
	for (int i = 0; i < 10; i++) {
		if (v[i] < 0) continue;
		int n = v[i];
		bool const evening = i == 4 && !(s->clock[11] & 2) && n >= 12;
		if (i == 4 && !(s->clock[11] & 2)) n = (n + 11) % 12 + 1;
		s->clock[i] = (uint8_t) ((s->clock[11] & 4 ? n : n / 10 * 16 + n % 10) | (evening ? 0x80 : 0));
	}
}
static int shown(const struct Twinkle* s, int i, int mask) {
	int const v = s->clock[i] & mask;
	return s->clock[11] & 4 ? v : (v >> 4) * 10 + (v & 15);
}
static void clockSet(struct Psx* p) {
	struct Twinkle* s = p->twinkle;
	struct tm t = { .tm_sec = shown(s, 0, 0x7F), .tm_min = shown(s, 2, 0x7F), .tm_hour = shown(s, 4, 0x7F), .tm_mday = shown(s, 7, 0x3F),
		.tm_mon = shown(s, 8, 0x1F) - 1, .tm_year = shown(s, 9, 0xFF) };
	if (!(s->clock[11] & 2)) t.tm_hour = t.tm_hour % 12 + (s->clock[4] & 0x80 ? 12 : 0);
	if (t.tm_year < 70) t.tm_year += 100;
	int64_t const was = s->clockBase + (p->cycles - s->clockFrom) / CPU_HZ;
	s->clockBase = (int64_t) timegm(&t);
	s->clockFrom = p->cycles;
	s->clockOff += s->clockBase - was;
}
void twinkleClock(struct Psx* p, int64_t now) {
	p->twinkle->clockBase = now + p->twinkle->clockOff;
	p->twinkle->clockFrom = p->cycles;
}
static void changed(struct Psx* p) {
	p->twinkle->dirty = true;
	p->twinkle->dirtyAt = p->cycles;
}

static uint8_t clockRead(struct Psx* p, int at) {
	struct Twinkle* s = p->twinkle;
	if (!(at & 1)) return s->clockAt;
	if (s->clockAt < 10) clockShows(p);
	if (s->clockAt == 10) return (uint8_t) ((s->clock[10] & 0x0F) | 0x20);
	if (s->clockAt == 12) return 0;
	if (s->clockAt == 13) return 0x80;  // (the battery is fine)
	return s->clock[s->clockAt];
}
static void clockWrite(struct Psx* p, int at, uint8_t v) {
	struct Twinkle* s = p->twinkle;
	if (!(at & 1)) {
		s->clockAt = v & 63;
		return;
	}
	if (s->clockAt == 12 || s->clockAt == 13) return;
	if (s->clockAt < 10) clockShows(p);
	bool const was = s->clock[11] & 0x80;
	if (s->clockAt == 11 && v & 0x80) clockShows(p);
	s->clock[s->clockAt] = v;
	if ((s->clockAt < 10 && !was) || (s->clockAt == 11 && was && !(v & 0x80))) clockSet(p);
	changed(p);
}

// --- the drive

static void driveMoved(struct Psx* p) {
	struct Twinkle* s = p->twinkle;
	bool const irq = scsiIrq(&s->scsi);
	if (irq && !s->irq) psxIrq(p, IRQ_LIGHTPEN);
	s->irq = irq;
	int64_t const next = scsiNext(&s->scsi);
	if (next != INT64_MAX) psxSchedule(p, next);
}

void twinkleDmaPump(struct Psx* p) {
	struct Twinkle* s = p->twinkle;
	struct Dma* d = &p->dma;
	uint32_t moved = 0;
	bool const out = d->chcr[5] & 1;
	while (d->remaining[5]) {
		if (out) {
			if (!scsiWants(&s->scsi)) break;
			if (!s->parts) s->part = dmaBoardRead(p, d->cursor[5]);
			scsiGive(&s->scsi, p->cycles, (uint8_t) (s->part >> 8 * s->parts));
		} else {
			if (!scsiHas(&s->scsi)) break;
			uint32_t const v = scsiTake(&s->scsi, p->cycles);
			s->part = (s->parts ? s->part : 0) | v << 8 * s->parts;
		}
		// (a transfer that ends within a word leaves the rest of it)
		bool const ends = !s->scsi.counter;
		if (++s->parts < 4 && !ends) continue;
		s->parts = 0;
		if (!out) dmaBoardWrite(p, d->cursor[5], s->part);
		d->cursor[5] += d->chcr[5] & 2 ? -4 : 4;
		d->remaining[5]--;
		moved++;
	}
	if (moved && !d->remaining[5]) {
		if (d->chcr[5] & 0x600) d->madr[5] = d->cursor[5] & 0xFFFFFF;
		d->doneAt[5] = p->cycles + (int64_t) moved * 40;
		psxSchedule(p, d->doneAt[5]);
	}
	driveMoved(p);
}

void twinkleRun(struct Psx* p) {
	scsiRun(&p->twinkle->scsi, p->cycles);
	twinkleDmaPump(p);
	if (p->twinkle->line) lineRun(p);
}

// --- the bus

static uint8_t inputs(const struct Twinkle* s, int port) {  // of its input chip
	switch (port) {
	case 0x07: {
		uint8_t v = 0xFF;
		if (s->held[0] & SYS573_START) v &= (uint8_t) ~1;
		if (s->held[1] & SYS573_START) v &= (uint8_t) ~2;
		if (s->held[0] & SYS573_BUTTON8) v &= (uint8_t) ~4;
		if (s->held[0] & SYS573_BUTTON9) v &= (uint8_t) ~8;
		if (s->held[0] & SYS573_TEST) v &= (uint8_t) ~0x10;
		if (s->held[0] & SYS573_SERVICE) v &= (uint8_t) ~0x20;
		return v;
	}
	case 0x0F: return s->tables[1];
	case 0x17: return s->tables[0];
	}
	return 0;  // (the volumes' sliders)
}

static uint16_t keys(const struct Twinkle* s) {
	static const uint32_t bits[7] = { SYS573_BUTTON1, SYS573_BUTTON2, SYS573_BUTTON3, SYS573_BUTTON4, SYS573_BUTTON5, SYS573_BUTTON6, SYS573_BUTTON7 };
	uint16_t v = 0xFFFF;
	for (int n = 0; n < 2; n++) for (int i = 0; i < 7; i++) if (s->held[n] & bits[i]) v &= (uint16_t) ~(1 << (n * 7 + i));
	if ((s->held[0] | s->held[1]) & SYS573_COIN) v &= (uint16_t) ~0x4000;
	return v;
}

uint16_t twinkleRead(struct Psx* p, uint32_t a) {
	struct Twinkle* s = p->twinkle;
	uint32_t const at = a & 0xFFFF;
	uint16_t v = 0;
	switch (a >> 16 & 0x1FFF) {
	case 0x1F00: return at < 0x800 ? twsRead(s->sound, p->cycles, at >> 1) : 0;
	case 0x1F20:
		if (at >= 0x20) return 0;
		v = scsiRead(&s->scsi, p->cycles, at >> 1 & 15);
		twinkleDmaPump(p);
		return v;
	case 0x1F21: v = at < 0x800 ? superRead(p, at >> 1) : 0; break;
	case 0x1F22: return at == 4 ? inputs(s, s->port) : 0;
	case 0x1F24: return at ? 0 : keys(s);
	case 0x1F28: return at ? 0 : (uint16_t) ((s->hasX76 ? x76Read(&s->x76) : s->i2c.out && s->i2c.sda) << 12);
	case 0x1F29: return clockRead(p, at >> 1 & 1);
	case 0x1F2A: return at >> 1 & 0x20 ? s->page : s->xram[s->page * 32 + (at >> 1 & 31)];
	}
	if (s->log) fprintf(stderr, "twinkle: read %08x (%04x) at %08x\n", a, v, p->cpu.pc);
	return v;
}

void twinkleWrite(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask) {
	struct Twinkle* s = p->twinkle;
	uint32_t const at = a & 0xFFFF;
	uint8_t const b = (uint8_t) v;
	switch (a >> 16 & 0x1FFF) {
	case 0x1F00:
		if (at < 0x800 && mask & 0xFF) twsWrite(s->sound, p->cycles, at >> 1, b);
		return;
	case 0x1F20:
		if (at >= 0x20 || !(mask & 0xFF)) return;
		scsiWrite(&s->scsi, p->cycles, at >> 1 & 15, b);
		twinkleDmaPump(p);
		return;
	case 0x1F21:
		if (at == 0x8000) s->fedAt = p->cycles;
		if (at >= 0x800) return;
		superWrite(p, at >> 1, b);
		break;
	case 0x1F22:
		if (at == 2) s->port = b;
		return;
	case 0x1F23: case 0x1F25: case 0x1F26: case 0x1F2B: return;  // the lamps, and the film's mixer
	case 0x1F27:
		if (at || !(mask & 0xFF)) return;
		s->security = b;
		if (s->hasX76) x76Write(&s->x76, b >> 3 & 1, b >> 4 & 1, b >> 2 & 1, false);
		else i2cLines(&s->i2c, b >> 3 & 1, b >> 4 & 1);
		return;
	case 0x1F29: clockWrite(p, at >> 1 & 1, b); return;
	case 0x1F2A:
		if (at >> 1 & 0x20) s->page = b & 0x7F;
		else s->xram[s->page * 32 + (at >> 1 & 31)] = b, changed(p);
		return;
	}
	if (s->log) fprintf(stderr, "twinkle: write %08x = %04x (%04x) at %08x\n", a, v, mask, p->cpu.pc);
}

void twinkleAudio(struct Psx* p, int16_t* samples, int n) {
	atapiAudio(&p->twinkle->scsi.drive, samples, n);
	twsMix(p->twinkle->sound, p->cycles, samples, n);
}
void twinkleInput(struct Psx* p, int player, uint32_t held) {
	p->twinkle->held[player & 3] = held;
	if (player < 2) twinkleTurn(p, player, (held & SYS573_RIGHT ? 5 : 0) - (held & SYS573_LEFT ? 5 : 0));
}
void twinkleTurn(struct Psx* p, int player, int moved) {
	p->twinkle->tables[player & 1] = (uint8_t) (p->twinkle->tables[player & 1] + moved);
}

// --- starting it, and what's kept

bool twinkleExpired(const struct Psx* p) {
	// (the faster modes let four times as long go by, for a CPU set slower than it is)
	return p->cycles - p->twinkle->fedAt > (p->mode == MODE_EXACT ? WATCHDOG : 4 * (int64_t) WATCHDOG);
}

void twinkleReset(struct Psx* p) {
	struct Twinkle* s = p->twinkle;
	scsiReset(&s->scsi);
	atapiReset(&s->scsi.drive);
	twsReset(s->sound, p->cycles);
	x76Reset(&s->x76);
	s->i2c.phase = I2C_IDLE, s->i2c.sda = s->i2c.scl = s->i2c.out = true;
	s->fedAt = p->cycles;
	s->irq = false;
	s->port = 0, s->parts = 0;
	memset(&s->serial, 0, sizeof s->serial);
	s->serial.at = SPOKEN;
	s->serial.player = 33;
}

bool twinkleStart(struct Psx* p, char* problem, size_t size) {
	const struct ArcMemory *program = arcMemory("maincpu:rom"), *lock = arcMemory("security");
	if (!program || program->size != BIOS_SIZE) {
		snprintf(problem, size, "the board's BIOS isn't there");
		return false;
	}
	if (arcGame.discCount < 2) {
		snprintf(problem, size, "it needs its program's disc and its hard disk");
		return false;
	}
	struct Twinkle* s = calloc(1, sizeof *s);
	if (!s) return false;
	struct Disc* disc = discOpen(arcGame.discs[0]);
	if (!disc) snprintf(problem, size, "its disc image can't be read");
	else s->sound = twsCreate(p->cycles, arcGame.discs[1], problem, size);
	if (!s->sound) {
		if (disc) discClose(disc);
		free(s);
		return false;
	}
	p->twinkle = s;
	p->board = true;
	scsiInit(&s->scsi, disc, DRIVE);
	s->line = !strcmp(arcGame.set->machine, "twinklex");
	s->hasX76 = lock && lock->size > I2C;
	if (s->hasX76) x76Load(&s->x76, lock->data, lock->size);
	else if (lock) memcpy(s->i2c.data, lock->data, lock->size);
	s->log = s->scsi.log = getenv("PSX_ARCLOG") != NULL;
	s->clock[11] = 2;
	twinkleReset(p);
	s->clockBase = 978307200;  // 2001: the frontend sets the real time
	s->clockFrom = p->cycles;
	spuSetBoard(p);
	memcpy(p->bios, program->data, BIOS_SIZE);
	psxRamMegabytes(p, 4);
	p->gpu.rowMask = 1023;  // (2 MB of VRAM; the software renderer at 1x draws it)
	p->softScale = 1;
	return true;
}
void twinkleStop(struct Psx* p) {
	if (!p->twinkle) return;
	spuSetBoard(NULL);
	twsDestroy(p->twinkle->sound);
	discClose(p->twinkle->scsi.drive.disc);
	free(p->twinkle);
	p->twinkle = NULL;
	p->board = false;
}

void twinkleState(struct Psx* p, struct SaveState* s) {
	struct Twinkle* b = p->twinkle;
	scsiState(&b->scsi, s, p->cycles);
	twsState(b->sound, s, p->cycles);
	STATE(s, b->irq);
	STATE(s, b->x76);
	STATE(s, b->i2c);
	STATE(s, b->clock);
	STATE(s, b->clockAt);
	STATE(s, b->xram);
	STATE(s, b->page);
	STATE(s, b->clockBase);
	STATE(s, b->clockFrom);
	STATE(s, b->port);
	STATE(s, b->tables);
	STATE(s, b->fedAt);
	STATE(s, b->part);
	STATE(s, b->parts);
	STATE(s, b->serial);
	if (!s->load || !s->data) return;
	STATE_BOOLS(&b->irq, &b->i2c.sda, &b->i2c.scl, &b->i2c.out, &b->serial.has, &b->serial.on, &b->serial.irq);
	if (b->serial.sentAt) b->serial.sentAt = stateClamp(b->serial.sentAt, 0, p->cycles + BYTE_TIME);
	x76Loaded(&b->x76);
	if (b->i2c.phase > I2C_READ) b->i2c.phase = I2C_IDLE;
	b->i2c.bit &= 15;
	b->clockAt &= 63, b->page &= 0x7F, b->parts &= 3;
	b->clockBase = stateClamp(b->clockBase, 0, (int64_t) 1 << 36);
	b->clockFrom = stateClamp(b->clockFrom, 0, p->cycles);
	b->fedAt = stateClamp(b->fedAt, 0, p->cycles);
	if (b->serial.at > SPOKEN) b->serial.at = SPOKEN;
	b->serial.sayAt = stateClamp(b->serial.sayAt, 0, p->cycles + THINK_TIME);
	changed(p);
}

struct Kept {
	char magic[8], set[16];
	uint8_t clock[64], xram[XRAM];
	int64_t clockOff;
};
int64_t twinkleSettingsDirty(const struct Psx* p) {
	return p->twinkle->dirty ? p->cycles - p->twinkle->dirtyAt + 1 : 0;
}
bool twinkleSaveSettings(struct Psx* p, const char* path) {
	struct Twinkle* s = p->twinkle;
	struct Kept k;
	memset(&k, 0, sizeof k);
	snprintf(k.magic, sizeof k.magic, "TWINKLE");
	snprintf(k.set, sizeof k.set, "%s", arcGame.set->name);
	memcpy(k.clock, s->clock, sizeof k.clock);
	memcpy(k.xram, s->xram, sizeof k.xram);
	k.clockOff = s->clockOff;
	char beside[4096];
	FILE* f = arcFileBegin(path, beside, sizeof beside);
	if (!f || !arcFileFinish(f, fwrite(&k, sizeof k, 1, f) == 1, beside, path)) return false;
	s->dirty = false;
	return true;
}
bool twinkleLoadSettings(struct Psx* p, const char* path) {
	struct Twinkle* s = p->twinkle;
	struct Kept k;
	FILE* f = arqFopen(path, "rb");
	if (!f) return false;
	bool const good = fread(&k, sizeof k, 1, f) == 1 && !strncmp(k.magic, "TWINKLE", sizeof k.magic) && !strncmp(k.set, arcGame.set->name, sizeof k.set);
	fclose(f);
	if (!good) return false;
	memcpy(s->clock, k.clock, sizeof k.clock);
	memcpy(s->xram, k.xram, sizeof k.xram);
	s->clock[11] &= 0x7F;
	s->clockOff = k.clockOff;
	s->dirty = false;
	return true;
}

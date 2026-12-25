/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/sys573.h"

#include "arcade/atapi.h"
#include "arcade/cartridge.h"
#include "arcade/digital.h"
#include "arcade/sets.h"
#include "psx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// Written from the chips' data sheets, with MAME's ksys573 driver read for how the board wires them.

enum { FLASH_SIZE = 0x200000, FLASH_SECTOR = 0x10000, NVRAM_SIZE = 0x2000 };

// A Fujitsu MBM29F016A: 2 MB in 64 KB sectors. Commands follow the unlock bytes AA and 55. Programming
// and erasing are done at once, so the status its reads give meanwhile is never seen.
struct Flash {
	uint8_t* data;
	uint8_t step;  // unlock bytes seen
	uint8_t mode;
	bool erase;    // 80 was given: the next command erases
};
enum { FLASH_READ, FLASH_IDENTIFY, FLASH_PROGRAM };

static uint8_t flashRead(const struct Flash* f, uint32_t a) {
	if (f->mode == FLASH_IDENTIFY) return (a & 0xFF) == 0 ? 0x04 : (a & 0xFF) == 1 ? 0xAD : 0;
	return f->data[a & (FLASH_SIZE - 1)];
}

static void flashWrite(struct Flash* f, uint32_t a, uint8_t v) {
	a &= FLASH_SIZE - 1;
	if (f->mode == FLASH_PROGRAM) {
		f->data[a] &= v;  // (bits only go to 0)
		f->mode = FLASH_READ;
		return;
	}
	if (v == 0xF0) {
		f->mode = FLASH_READ;
		f->step = 0;
		f->erase = false;
		return;
	}
	if (f->step == 0 && v == 0xAA) {
		f->step = 1;
		return;
	}
	if (f->step == 1 && v == 0x55) {
		f->step = 2;
		return;
	}
	bool const unlocked = f->step == 2, erase = f->erase;
	f->step = 0;
	f->erase = false;
	if (!unlocked) return;
	if (erase) {
		if (v == 0x30) memset(f->data + (a & ~(uint32_t) (FLASH_SECTOR - 1)), 0xFF, FLASH_SECTOR);
		else if (v == 0x10) memset(f->data, 0xFF, FLASH_SIZE);
	} else if (v == 0x80) f->erase = true;
	else if (v == 0x90) f->mode = FLASH_IDENTIFY;
	else if (v == 0xA0) f->mode = FLASH_PROGRAM;
}

// National's ADC0834: 4 channels, read a bit at a time. After CS falls: a start bit, single-ended or
// differential, odd or even, select, then a clock to settle and the 8 bits from the highest.
struct Adc {
	uint8_t in[4];
	bool cs, clock, di, out;
	uint8_t bits, setup, value;
};

// Its SARS line: high from the channel's last bit until the value's 8 bits are out
static bool adcBusy(const struct Adc* c) {
	return !c->cs && c->bits >= 4 && c->bits < 13;
}

static void adcWrite(struct Adc* c, bool cs, bool clock, bool di) {
	if (cs) {
		c->bits = c->setup = 0;
		c->out = true;
	} else if (clock && !c->clock) {
		// (it takes its input as the clock rises)
		if (c->bits == 0) {
			if (di) c->bits = 1;
		} else if (c->bits < 4) {
			c->setup = (uint8_t) (c->setup << 1 | di);
			if (++c->bits == 4) {
				bool const single = c->setup & 4, odd = c->setup & 2;
				int const pair = (c->setup & 1) * 2;
				if (single) {
					c->value = c->in[pair + odd];
				} else {
					int const d = c->in[pair + odd] - c->in[pair + !odd];
					c->value = d < 0 ? 0 : (uint8_t) d;
				}
			}
		}
	} else if (!clock && c->clock && c->bits >= 4) {
		// (and gives its output as it falls: a leading 0, then the value)
		int const n = c->bits - 4;
		c->out = n == 0 ? 0 : n <= 8 ? c->value >> (8 - n) & 1 : n <= 15 ? c->value >> (n - 8) & 1 : 0;
		if (c->bits < 255) c->bits++;
	}
	c->cs = cs;
	c->clock = clock;
	c->di = di;
}

// A dance stage's board (GN845-PWB(B)), one for each side. The game clocks 13 bits to it; at the right ones it
// answers over two of the side's own sensor lines for 22 clocks, which is how the game knows it's there.
struct Stage {
	bool clock;
	uint16_t shift;
	uint8_t answering;  // clocks into the answer, from 1 (0: none)
};
enum { STAGE_WORD = 0xC90, STAGE_ANSWER = 22 };

static void stageWrite(struct Stage* g, bool data, bool clock) {
	if (clock && !g->clock) {
		g->shift = (uint16_t) (g->shift >> 1 | data << 12);
		if (g->answering) {
			if (++g->answering > STAGE_ANSWER) g->answering = 0;
		} else if (g->shift == STAGE_WORD) {
			g->answering = 1;
		}
	}
	g->clock = clock;
}

// The sensors a side lets through: while it answers, up is high on every second clock and right on two
static uint32_t stageLines(const struct Stage* g) {
	if (!g->answering) return 0xFF;
	int const n = g->answering - 1;
	return (0xFF & ~(uint32_t) (SYS573_RIGHT | SYS573_UP)) | (n & 1 ? SYS573_UP : 0) | (n == 1 || n == 2 ? SYS573_RIGHT : 0);
}

struct Sys573 {
	struct Flash flash[8];  // pairs, the even bytes' chip then the odd's
	struct Flash* card[2];  // what's in the PC card slots: flash cards, of the same chips
	int cardChips[2];
	struct Adc adc;
	uint16_t control, security;
	uint8_t nvram[NVRAM_SIZE];  // an M48T58's, its last 8 bytes the clock's registers
	int64_t clockBase, clockAt;  // the seconds since 1970 it showed at a cycle
	const uint8_t* h8;  // what the I/O microcontroller answers at power-on, 4 bits a clock
	uint32_t h8Size, h8At;
	bool h8Clock;
	uint32_t held[2];
	bool hasStage;
	struct Stage stage[2];
	struct Atapi drive;
	bool driveIrq;
	struct Cartridge cartridges[2];  // the game's, and the one it's installed with, if it has one
	struct Cartridge* cartridge;     // the one in the slot
	struct Digital* digital;  // its sound board, when the game has one
	bool log;
};

// --- the M48T58's clock: BCD, copied out while its read bit is set

static uint8_t bcd(int v) {
	return (uint8_t) (v / 10 << 4 | v % 10);
}
static int unbcd(uint8_t v) {
	return (v >> 4) * 10 + (v & 15);
}

static void clockShow(struct Psx* p, struct Sys573* s) {
	uint8_t* r = s->nvram + NVRAM_SIZE - 8;
	if (r[0] & 0xC0) return;  // (held while it's read or written)
	time_t const now = (time_t) (s->clockBase + (p->cycles - s->clockAt) / CPU_HZ);
	struct tm t;
	gmtime_r(&now, &t);
	r[1] = (r[1] & 0x80) | bcd(t.tm_sec);
	r[2] = bcd(t.tm_min);
	r[3] = bcd(t.tm_hour);
	r[4] = (r[4] & 0xC0) | (uint8_t) (t.tm_wday + 1);
	r[5] = bcd(t.tm_mday);
	r[6] = bcd(t.tm_mon + 1);
	r[7] = bcd(t.tm_year % 100);
}

static void nvramWrite(struct Psx* p, struct Sys573* s, uint32_t a, uint8_t v) {
	uint8_t* r = s->nvram + NVRAM_SIZE - 8;
	if (a == NVRAM_SIZE - 8) {
		clockShow(p, s);
		bool const set = (r[0] & 0x80) && !(v & 0x80);
		r[0] = v;
		if (set) {
			struct tm t = { .tm_sec = unbcd(r[1] & 0x7F), .tm_min = unbcd(r[2] & 0x7F), .tm_hour = unbcd(r[3] & 0x3F),
			                .tm_mday = unbcd(r[5] & 0x3F), .tm_mon = unbcd(r[6] & 0x1F) - 1, .tm_year = unbcd(r[7]) + (unbcd(r[7]) < 70 ? 100 : 0) };
			s->clockBase = (int64_t) timegm(&t);
			s->clockAt = p->cycles;
		}
		return;
	}
	s->nvram[a] = v;
}

// --- the bus

static uint32_t in1(struct Psx* p, struct Sys573* s) {
	// (DIP 4 is on, it starts from flash, but for the installation cartridge, which goes with it off. The bits not wired to anything known read 0, as in MAME's notes; so do
	// the cartridge's converter's, 8 and 9, and the JVS port's, 19 to 21, with nothing there. Empty PC card slots, 26
	// and 27, read 1)
	uint32_t v = 0x1F001007;
	if (s->cartridge != s->cartridges) v |= 8;
	for (int i = 0; i < 2; i++) if (s->card[i]) v &= ~(0x04000000u << i);
	if (s->h8) v |= (uint32_t) (s->h8[s->h8At] & 15) << 4;
	if (s->adc.out) v |= 0x10000;
	if (adcBusy(&s->adc)) v |= 0x20000;
	if (cartridgeData(s->cartridge)) v |= 0x40000;
	if (cartridgeId(s->cartridge, p->cycles)) v |= 0x4000;
	if (s->held[0] & SYS573_COIN) v &= ~0x01000000u;
	if (s->held[1] & SYS573_COIN) v &= ~0x02000000u;
	if ((s->held[0] | s->held[1]) & SYS573_SERVICE) v &= ~0x10000000u;
	return v;
}

static uint32_t in2(struct Sys573* s) {
	uint32_t v = 0xFFFFFFFF & ~((s->held[0] & 0xFF) << 8 | (s->held[1] & 0xFF));
	if (s->hasStage) v &= 0xFFFF0000 | stageLines(&s->stage[0]) << 8 | stageLines(&s->stage[1]);
	return v;
}

static uint32_t in3(struct Sys573* s) {
	uint32_t v = (s->held[0] & 0xB00) | (s->held[1] & 0xB00) << 16;
	if ((s->held[0] | s->held[1]) & SYS573_TEST) v |= 0x400;
	return ~v;
}

// The drive's interrupt is the CPU's 10, and it's next to be run when it's done with what it's at
static void driveMoved(struct Psx* p, struct Sys573* s) {
	bool const irq = s->drive.irq && !(s->drive.control & 2);
	if (irq && !s->driveIrq) psxIrq(p, IRQ_LIGHTPEN);
	s->driveIrq = irq;
	if (s->drive.due) psxSchedule(p, s->drive.due);
}

static void cartridgeLines(struct Psx* p, struct Sys573* s) {
	cartridgeWrite(s->cartridge, p->cycles, (uint8_t) s->security, !(s->control & 0x40));
}

void sys573Run(struct Psx* p) {
	struct Sys573* s = p->sys573;
	atapiRun(&s->drive, p->cycles);
	driveMoved(p, s);
	sys573DmaPump(p);
}

bool sys573Cartridge(const struct Psx* p) {
	return p->sys573->cartridge->lock != LOCK_NONE;
}

void sys573Audio(struct Psx* p, int16_t* samples, int n) {
	atapiAudio(&p->sys573->drive, samples, n);
	if (p->sys573->digital) digitalAudio(p->sys573->digital, p->cycles, samples, n);
}

// The pair of chips behind the flash window, NULL for none: the board's 16 MB, then the two cards', which repeat
static struct Flash* flashAt(struct Sys573* s, uint32_t a, uint32_t* o) {
	uint32_t const at = (uint32_t) (s->control & 0x3F) << 22 | (a & 0x3FFFFF);
	*o = (at & 0x3FFFFF) >> 1;
	if (at < 0x1000000) return &s->flash[at >> 22 << 1];
	int const slot = (int) (at >> 26) - 1;
	if (slot < 0 || slot > 1 || !s->card[slot]) return NULL;
	return &s->card[slot][(at >> 22 & 15) << 1 & (uint32_t) (s->cardChips[slot] - 1)];
}

static uint16_t readInner(struct Psx* p, struct Sys573* s, uint32_t a) {
	if (a < 0x1F400000) {
		uint32_t o;
		struct Flash* f = flashAt(s, a, &o);
		return f ? (uint16_t) (flashRead(&f[0], o) | flashRead(&f[1], o) << 8) : 0xFFFF;
	}
	int const high = a & 2 ? 16 : 0;
	switch (a & ~3u) {
	case 0x1F400000: return 0xFFFF;
	case 0x1F400004: return (uint16_t) (in1(p, s) >> high);
	case 0x1F400008: return high ? 0 : (uint16_t) in2(s);
	case 0x1F40000C: return (uint16_t) (in3(s) >> high);
	}
	if ((a & ~0x4000Fu) == 0x1F480000) {
		uint16_t const v = atapiRead(&s->drive, p->cycles, a >> 1 & 7, a & 0x40000);
		driveMoved(p, s);
		return v;
	}
	if (a == 0x1F500000) return s->control;
	if (a >= 0x1F620000 && a < 0x1F624000) {
		uint32_t const o = (a & 0x3FFF) >> 1;
		if (o >= NVRAM_SIZE - 8) clockShow(p, s);
		return s->nvram[o];
	}
	if (s->digital && a >= 0x1F640000 && a < 0x1F640100) return digitalRead(s->digital, p->cycles, a & 0xFE);
	if (a == 0x1F6A0000) return s->security;
	return 0xFFFF;
}

uint16_t sys573Read(struct Psx* p, uint32_t a) {
	struct Sys573* s = p->sys573;
	uint16_t const v = readInner(p, s, a);
	if (s->log && a >= 0x1F400000 && (a < 0x1F620000 || a >= 0x1F624000)) fprintf(stderr, "573 r %08x = %04x pc %08x frame %u\n", a, v, p->cpu.pc, p->frames);
	return v;
}

void sys573Write(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask) {
	struct Sys573* s = p->sys573;
	if (s->log && a >= 0x1F400000 && a != 0x1F5C0000 && (a < 0x1F620000 || a >= 0x1F624000)) fprintf(stderr, "573 w %08x = %04x & %04x pc %08x frame %u\n", a, v, mask, p->cpu.pc, p->frames);
	if (a < 0x1F400000) {
		uint32_t o;
		struct Flash* f = flashAt(s, a, &o);
		if (f) {
			if (mask & 0xFF) flashWrite(&f[0], o, (uint8_t) v);
			if (mask & 0xFF00) flashWrite(&f[1], o, (uint8_t) (v >> 8));
		}
	} else if (a == 0x1F400000) {
		adcWrite(&s->adc, v & 2, v & 4, v & 1);
		bool const clock = v & 0x100;
		if (clock && !s->h8Clock && s->h8At + 1 < s->h8Size) s->h8At++;
		s->h8Clock = clock;
	} else if ((a & ~0x4000Fu) == 0x1F480000) {
		atapiWrite(&s->drive, p->cycles, a >> 1 & 7, a & 0x40000, v);
		driveMoved(p, s);
	} else if (a == 0x1F560000) {
		if (!(v & 1)) atapiReset(&s->drive);
		driveMoved(p, s);
	} else if (a == 0x1F500000) {
		s->control = (uint16_t) ((s->control & ~mask) | (v & mask));
		cartridgeLines(p, s);
	} else if (a >= 0x1F620000 && a < 0x1F624000) {
		if (mask & 0xFF) nvramWrite(p, s, (a & 0x3FFF) >> 1, (uint8_t) v);
	} else if (s->digital && a >= 0x1F640000 && a < 0x1F640100) {
		digitalWrite(s->digital, p->cycles, a & 0xFE, v);
		if (s->hasStage && ((a & 0xFE) == 0xE0 || (a & 0xFE) == 0xE4)) stageWrite(&s->stage[a >> 2 & 1], v & 0x1000, v & 0x2000);
	} else if (s->hasStage && (a == 0x1F640080 || a == 0x1F640088)) {  // (its other bits and 90, 98 are lamps)
		stageWrite(&s->stage[a >> 3 & 1], v & 0x20, v & 4);
	} else if (a == 0x1F6A0000) {
		s->security = (uint16_t) ((s->security & ~mask) | (v & mask));
		cartridgeLines(p, s);
	}
	// (0x1F5C0000 the watchdog, 0x1F600000 the lamps)
}

// The words the drive has ready, for a transfer waiting on them. The bus takes about 40 cycles for each.
void sys573DmaPump(struct Psx* p) {
	struct Sys573* s = p->sys573;
	struct Dma* d = &p->dma;
	uint32_t moved = 0;
	while (d->remaining[5] && atapiHasData(&s->drive)) {
		uint32_t v = atapiRead(&s->drive, p->cycles, 0, false);
		v |= (uint32_t) atapiRead(&s->drive, p->cycles, 0, false) << 16;
		dmaBoardWrite(p, d->cursor[5], v);
		d->cursor[5] += d->chcr[5] & 2 ? -4 : 4;
		d->remaining[5]--;
		moved++;
	}
	if (!moved) return;
	int64_t const took = (int64_t) moved * 40;
	if (s->drive.due) s->drive.due += took;  // (it goes on once its data is out)
	if (!d->remaining[5]) {
		if (d->chcr[5] & 0x600) d->madr[5] = d->cursor[5] & 0xFFFFFF;
		d->doneAt[5] = p->cycles + took;
		psxSchedule(p, d->doneAt[5]);
	}
	driveMoved(p, s);
}

void sys573Input(struct Psx* p, int player, uint32_t held) {
	p->sys573->held[player & 1] = held;
}

void sys573Analog(struct Psx* p, int channel, uint8_t value) {
	p->sys573->adc.in[channel & 3] = value;
}

// The cartridge for what's next: the installation's, when there is one, until the game is in the flash
static void fitCartridge(struct Sys573* s) {
	bool blank = true;
	for (int i = 0; i < 0x1000 && blank; i++) blank = s->flash[0].data[i] == 0xFF && s->flash[1].data[i] == 0xFF;
	s->cartridge = &s->cartridges[blank && s->cartridges[1].lock != LOCK_NONE];
}

void sys573Reset(struct Psx* p) {
	struct Sys573* s = p->sys573;
	fitCartridge(s);
	s->control = s->security = 0;
	s->h8At = 0;
	s->h8Clock = false;
	atapiReset(&s->drive);
	s->driveIrq = false;
	cartridgeReset(s->cartridge);
	memset(s->stage, 0, sizeof s->stage);
	if (s->digital) digitalReset(s->digital, p->cycles);
	for (int i = 0; i < 8; i++) {
		s->flash[i].step = s->flash[i].mode = 0;
		s->flash[i].erase = false;
	}
	for (int k = 0; k < 2; k++) {
		for (int i = 0; i < s->cardChips[k]; i++) {
			s->card[k][i].step = s->card[k][i].mode = 0;
			s->card[k][i].erase = false;
		}
	}
}

// What the machines (by MAME's names for them) have besides the board: the digital sound board, a dance stage
// wired to it, and flash cards in the two PC card slots, in MB
static const struct {
	const char* name;
	bool digital, stage;
	uint8_t cards[2];
} machines[] = {
	{ "ddr3m", 1, 1, { 0, 32 } }, { "ddr3mp", 1, 1, { 0, 32 } }, { "ddrusa", 1, 1, { 0, 0 } },
	{ "ddr5m", 1, 1, { 0, 32 } }, { "dsfdct", 1, 1, { 0, 32 } }, { "dsfdr", 1, 1, { 0, 0 } },
	{ "dsem", 1, 1, { 0, 0 } }, { "dsem2", 1, 1, { 0, 32 } }, { "ddrsolo", 1, 0, { 0, 0 } },
	{ "ddrsbm", 1, 0, { 0, 0 } }, { "ddrs2k", 1, 0, { 0, 0 } }, { "ddr4ms", 1, 0, { 0, 32 } },
	{ "drmn2m", 1, 0, { 0, 0 } }, { "drmn4m", 1, 0, { 0, 0 } }, { "drmn9m", 1, 0, { 0, 0 } },
	{ "drmn10m", 1, 0, { 0, 0 } }, { "gtrfrk3m", 1, 0, { 16, 0 } }, { "gtrfrk5m", 1, 0, { 32, 0 } },
	{ "gtrfrk7m", 1, 0, { 32, 0 } }, { "gtfrk10m", 1, 0, { 32, 0 } }, { "gtfrk11m", 1, 0, { 32, 0 } },
	{ "dmx", 1, 0, { 0, 0 } }, { "mamboagg", 1, 0, { 0, 0 } }, { "mamboagga", 1, 0, { 0, 0 } },
	{ "gchgchmp", 0, 0, { 16, 0 } }, { "ddr2ml", 0, 0, { 16, 0 } }, { "ddrbocd", 0, 0, { 16, 0 } },
	{ "gtrfrk2m", 0, 0, { 32, 0 } }, { "gtrfrk2ml", 0, 0, { 32, 0 } }, { "pnchmn", 0, 0, { 32, 0 } },
	{ "animechmp", 0, 0, { 32, 0 } }, { "gbbchmp", 0, 0, { 32, 0 } }, { "pnchmn2", 0, 0, { 32, 64 } },
	{ "dsfdcta", 0, 0, { 0, 32 } }, { "gunmania", 0, 0, { 0, 32 } },
};

// A card of so many MB, with what the set has of it
static bool insertCard(struct Sys573* s, int slot, int megabytes) {
	int const chips = megabytes / 2;
	if (!(s->card[slot] = calloc((size_t) chips, sizeof *s->card[slot]))) return false;
	s->cardChips[slot] = chips;
	for (int i = 0; i < chips; i++) {
		if (!(s->card[slot][i].data = malloc(FLASH_SIZE))) return false;
		memset(s->card[slot][i].data, 0xFF, FLASH_SIZE);
		char tag[32];
		snprintf(tag, sizeof tag, "pccard%d:%dmb:%d%c", slot + 1, megabytes, i / 2 + 1, i & 1 ? 'u' : 'l');
		const struct ArcMemory* m = arcMemory(tag);
		if (m) memcpy(s->card[slot][i].data, m->data, m->size < FLASH_SIZE ? m->size : FLASH_SIZE);
	}
	return true;
}

bool sys573Start(struct Psx* p, char* problem, size_t size) {
	static const char* const chips[8] = { "29f016a.31m", "29f016a.27m", "29f016a.31l", "29f016a.27l", "29f016a.31j", "29f016a.27j", "29f016a.31h", "29f016a.27h" };
	const struct ArcMemory* bios = arcMemory("maincpu:rom");
	if (!bios || bios->size != BIOS_SIZE) {
		snprintf(problem, size, "the board's BIOS isn't there");
		return false;
	}
	struct Sys573* s = calloc(1, sizeof *s);
	if (!s) return false;
	p->sys573 = s;
	for (int i = 0; i < 8; i++) {
		const struct ArcMemory* m = arcMemory(chips[i]);
		if (!(s->flash[i].data = malloc(FLASH_SIZE))) {
			sys573Stop(p);
			snprintf(problem, size, "not enough memory");
			return false;
		}
		memset(s->flash[i].data, 0xFF, FLASH_SIZE);  // (erased, for a game that installs itself from its disc)
		if (m) memcpy(s->flash[i].data, m->data, m->size < FLASH_SIZE ? m->size : FLASH_SIZE);
	}
	const struct ArcMemory* nvram = arcMemory("m48t58");
	if (nvram) memcpy(s->nvram, nvram->data, nvram->size < NVRAM_SIZE ? nvram->size : NVRAM_SIZE);
	s->nvram[NVRAM_SIZE - 8] = 0;
	const struct ArcMemory* h8 = arcMemory("h8_response");
	if (h8 && h8->size) {
		s->h8 = h8->data;
		s->h8Size = h8->size;
	}
	for (int i = 0; i < 2; i++) {
		const struct ArcMemory* lock = arcMemory(i ? "cassette:install:eeprom" : "cassette:game:eeprom");
		const struct ArcMemory* id = arcMemory(i ? "cassette:install:id" : "cassette:game:id");
		cartridgeLoad(&s->cartridges[i], lock ? lock->data : NULL, lock ? lock->size : 0, id ? id->data : NULL, id ? id->size : 0);
	}
	fitCartridge(s);
	struct Disc* disc = NULL;
	if (*arcGame.disc && !(disc = discOpen(arcGame.disc))) {
		sys573Stop(p);
		snprintf(problem, size, "its disc image can't be read");
		return false;
	}
	atapiInit(&s->drive, disc);
	spuSetBoard(p);
	s->clockBase = 978307200;  // 2001: the frontend sets the real time
	s->clockAt = p->cycles;
	s->adc.out = s->adc.cs = true;
	for (int i = 0; i < 4; i++) s->adc.in[i] = 0x80;
	s->hasStage = !strcmp(arcGame.set->init, "ddr");
	for (size_t i = 0; i < sizeof machines / sizeof *machines; i++) {
		if (strcmp(arcGame.set->machine, machines[i].name)) continue;
		bool made = true;
		for (int k = 0; k < 2; k++) if (machines[i].cards[k]) made = made && insertCard(s, k, machines[i].cards[k]);
		if (machines[i].digital) {
			s->hasStage = machines[i].stage;
			uint8_t* number = arcChipFile("k573_dio", 0x2B977F4D, 8);
			s->digital = digitalCreate(number, !strcmp(arcGame.set->machine, "ddrsbm"));
			free(number);
			made = made && s->digital;
		}
		if (!made) {
			sys573Stop(p);
			snprintf(problem, size, "not enough memory");
			return false;
		}
	}
	s->log = getenv("PSX_ARCLOG") != NULL;
	s->drive.log = s->log;
	memcpy(p->bios, bios->data, BIOS_SIZE);
	psxRamMegabytes(p, 4);
	p->gpu.rowMask = 1023;  // (2 MB of VRAM; the software renderer at 1x draws it)
	p->softScale = 1;
	return true;
}

void sys573Stop(struct Psx* p) {
	if (!p->sys573) return;
	spuSetBoard(NULL);
	for (int i = 0; i < 8; i++) free(p->sys573->flash[i].data);
	for (int k = 0; k < 2; k++) {
		for (int i = 0; i < p->sys573->cardChips[k]; i++) free(p->sys573->card[k][i].data);
		free(p->sys573->card[k]);
	}
	digitalFree(p->sys573->digital);
	if (p->sys573->drive.disc) discClose(p->sys573->drive.disc);
	free(p->sys573);
	p->sys573 = NULL;
}

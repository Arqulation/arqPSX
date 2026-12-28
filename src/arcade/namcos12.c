/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// What the board does is from MAME's notes (src/mame/namco/namcos12.cpp, by smf, R. Belmont and others)
#include "namcos12.h"

#include "psx.h"
#include "cdxa.h"
#include "h8300h.h"
#include "jvs.h"
#include "namco.h"
#include "sets.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum {
	SHARED = 0x8000,        // words
	CHIP_CYCLE = 2,         // of the CPU's: the H8 goes at 16.9344 MHz
	WINDOW = 0x200000,
	CLOCK_BITS = 56,
};
enum { VBLANK_PIN = 1, CLOCK_SERIAL = 1 };
enum Banks { BANK_WHOLE, BANK_PARTS };

// The kart game's link board: an H8/3002 of its own at 14.7456 MHz, whose program the game puts in the 64 KB they share.
// Nothing is at the other end of its cable
struct Link {
	struct H8 chip;
	int64_t at;                    // the CPU's cycle at the chip's cycle 0
	uint8_t ram[0x20000], small[0x400];  // (big-endian, as the chip has them; the first 64 KB are shared)
	uint16_t registers[64];
	bool runs;
};

struct Sys12 {
	struct H8 chip;
	struct NamcoVoices voices;
	struct NamcoEeprom eeprom;
	uint16_t shared[SHARED];
	int64_t chipAt;      // the CPU's cycle at the H8's cycle 0
	uint32_t bank, dmaOffset;
	uint32_t asked[2];   // the questions of the tag game's ROM board, and its own DMA's offset
	uint32_t tagOffset;
	uint32_t askedCount;
	bool tagDma;
	uint8_t portA, portB;
	bool vblank, clockOn, clockLine;
	uint8_t clockBit, clockRegs[7];
	int64_t clockBase, clockAt;  // the seconds since 1970 it showed at a cycle
	// Not in the state:
	struct Link* link;
	struct Cdxa* cdxa;
	struct Jvs* jvs;               // the I/O boards of the games that aren't for a JAMMA cabinet
	struct H8Bus bus, linkBus;
	const uint8_t *program, *banked;
	uint32_t programSize, bankedSize;
	uint32_t dmaAt;
	const uint8_t* dmaFrom;
	uint32_t dmaSize;
	enum Banks banks;
	bool tag, guns, rifle, copies, log;  // (rifle: a gun that the H8 reads as two of its analog inputs)
	uint32_t held[4];
	uint16_t gun[4], analog[4];
};

// (the H8's calls have no argument for whose they are: the one board there is)
static struct Psx* machine;

static int64_t chipNow(const struct Sys12* s) {
	return s->chipAt + s->chip.clock * CHIP_CYCLE;
}

// --- the controls

static uint8_t bits(uint32_t v, const char* order) {  // which of v's bits each of a byte's is, from its highest; -: none
	uint8_t out = 0;
	for (int i = 0; i < 8; i++) if (order[i] != '-') out |= (uint8_t) ((v >> (order[i] - 'a') & 1) << (7 - i));
	return out;
}

static uint8_t switches(const struct Sys12* s, uint32_t n) {
	if (s->jvs) return 0xFF;
	uint32_t const p1 = namcoPort("JVS_PLAYER1", 0, s->held, 0), p2 = namcoPort("JVS_PLAYER2", 0, s->held, 0);
	switch (n) {
	case 0: return (uint8_t) ~bits(p2, "hpabfedc");  // start, buttons 3, 2, 1, up, down, left, right
	case 1: return (uint8_t) ~bits(p1, "hpabfedc");
	case 2: {
		uint32_t const test = namcoPort("JVS_SYSTEM", 0, s->held, 0) >> 7 & 1;
		uint32_t const coin1 = namcoPort("JVS_COIN1", 0, s->held, 0) & 1, coin2 = namcoPort("JVS_COIN2", 0, s->held, 0) & 1;
		return (uint8_t) ~((p1 >> 6 & 1) << 7 | test << 6 | coin1 << 5 | coin2 << 4 |
			(p1 >> 11 & 1) << 3 | (p2 >> 11 & 1) << 2 | (p1 >> 10 & 1) << 1 | (p2 >> 10 & 1));
	}
	case 3: return (uint8_t) ~(bits(p2, "mno-----") | bits(p1, "----mno-"));
	}
	return 0xFF;
}

// --- the clock (an Epson R4543): 56 bits from the seconds up, each byte in BCD

static uint8_t bcd(int v) {
	return (uint8_t) (v / 10 << 4 | v % 10);
}
static void clockSelect(struct Sys12* s) {
	bool const on = (s->portB & 0x20) && (s->portA & 1);
	if (on && !s->clockOn) {
		time_t const now = (time_t) (s->clockBase + (machine->cycles - s->clockAt) / CPU_HZ);
		struct tm const t = *gmtime(&now);
		s->clockRegs[0] = bcd(t.tm_sec % 60), s->clockRegs[1] = bcd(t.tm_min), s->clockRegs[2] = bcd(t.tm_hour);
		s->clockRegs[3] = (uint8_t) (t.tm_wday ? t.tm_wday : 7);
		s->clockRegs[4] = bcd(t.tm_mday), s->clockRegs[5] = bcd(t.tm_mon + 1), s->clockRegs[6] = bcd(t.tm_year % 100);
		s->clockBit = 0;
	}
	s->clockOn = on;
}
static void serialClock(unsigned serial, bool level) {
	struct Sys12* s = machine->sys12;
	if (serial != CLOCK_SERIAL) return;
	// (it goes on as the H8's clock falls)
	if (s->clockOn && s->clockLine && !level && s->clockBit < CLOCK_BITS) {
		h8Line(&s->chip, CLOCK_SERIAL, s->clockRegs[s->clockBit / 8] >> (s->clockBit & 7) & 1);
		if (++s->clockBit == 28) s->clockBit = 32;  // (the day of the week is four bits)
	}
	s->clockLine = level;
}

// --- the H8's side

static uint8_t chipRead(uint32_t a) {
	struct Sys12* s = machine->sys12;
	if (a >= 0x080000 && a < 0x090000) return (uint8_t) (s->shared[(a & 0xFFFF) >> 1] >> (a & 1 ? 0 : 8));
	if (a >= 0x280000 && a < 0x288000) return (uint8_t) (namcoVoicesRead(&s->voices, chipNow(s), (a & 0x7FFF) >> 1) >> (a & 1 ? 0 : 8));
	if (a >= 0x300000 && a < 0x300004) return switches(s, a & 3);
	if (s->log && (a & ~0x31u) != 0x300000) fprintf(stderr, "sys12: H8 reads %06x at %06x\n", a, s->chip.PC);
	return 0;
}
// What the H8 reads that stays as it is while it runs alone: everything but the C352, which goes on with the H8's clock
static bool chipSteady(uint32_t a) {
	return a < 0x280000 || a >= 0x288000;
}
static void chipWrite(uint32_t a, uint8_t v) {
	struct Sys12* s = machine->sys12;
	unsigned const shift = a & 1 ? 0 : 8;
	if (a >= 0x080000 && a < 0x090000) {
		uint16_t* const to = &s->shared[(a & 0xFFFF) >> 1];
		*to = (uint16_t) ((*to & (0xFF00 >> shift)) | v << shift);
	} else if (a >= 0x280000 && a < 0x288000) {
		namcoVoicesWrite(&s->voices, chipNow(s), (a & 0x7FFF) >> 1, (uint16_t) (v << shift), (uint16_t) (0xFF << shift));
	} else if (s->log && (a & ~0x31u) != 0x300000) {
		fprintf(stderr, "sys12: H8 writes %06x = %02x at %06x\n", a, v, s->chip.PC);
	}
}
// (the C352 takes its keys only as a whole word)
static void chipWriteWord(uint32_t a, uint16_t v) {
	struct Sys12* s = machine->sys12;
	if (a >= 0x080000 && a < 0x090000) {
		s->shared[(a & 0xFFFF) >> 1] = v;
	} else if (a >= 0x280000 && a < 0x288000) {
		namcoVoicesWrite(&s->voices, chipNow(s), (a & 0x7FFF) >> 1, v, 0xFFFF);
	} else {
		chipWrite(a, (uint8_t) (v >> 8));
		chipWrite(a + 1, (uint8_t) v);
	}
}
static uint8_t chipIn(enum H8Port port) {
	struct Sys12* s = machine->sys12;
	switch (port) {
	case H8_P6: return s->jvs && jvsReady(s->jvs) ? 0xFD : 0xFF;  // (bit 1: the JVS boards have no addresses yet)
	case H8_P7: return (uint8_t) namcoPort("DSW", 0xFF, s->held, 0);
	case H8_P8: return s->jvs ? 0xFF : 0xEF;  // (bit 4: there are some)
	case H8_PB: return (uint8_t) (s->vblank << 7 | (s->portB & 0x7F) | 0x7F);
	default: return 0xFF;
	}
}
static void chipOut(enum H8Port port, uint8_t data) {
	struct Sys12* s = machine->sys12;
	if (port == H8_PA) s->portA = data;
	else if (port == H8_PB) s->portB = data & 0x7F;
	else return;
	clockSelect(s);
}
static uint16_t chipAnalog(unsigned channel) {
	static const char* const tags[4] = { "ADC_0", "ADC_1", "ADC_2", "ADC_3" };
	struct Sys12* s = machine->sys12;
	if (channel > 3) return 0;
	return s->rifle || (s->jvs && !channel) ? s->analog[channel] : (uint16_t) namcoPort(tags[channel], 0, s->held, s->analog[channel]);
}

// (a line's bit is 147 of the H8's cycles)
enum { JVS_BIT = 147, JVS_SLICE = 2048 };
static void chipSent(unsigned serial, bool level) {
	struct Sys12* s = machine->sys12;
	if (!serial && s->jvs) jvsSent(s->jvs, s->chip.clock, level);
}
static void jvsRun(struct Sys12* s, int64_t to) {
	struct Jvs* const j = s->jvs;
	while (s->chip.clock < to) {
		// (in slices shorter than the time before an answer, so that none is late)
		int64_t until = s->chip.clock + JVS_SLICE;
		if (until > to) until = to;
		if (j->next && j->next < until) until = j->next;
		if (until > s->chip.clock) h8Run(&s->chip, &s->bus, until);
		if (j->next && s->chip.clock >= j->next) h8Line(&s->chip, 0, jvsBit(j));
	}
}

static uint8_t* linkByte(uint32_t a) {
	struct Link* l = machine->sys12->link;
	if (a < 0x20000) return &l->ram[a];
	if (a >= 0x200000 && a < 0x200200) return &l->small[a & 0x1FF];
	if (a >= 0x400000 && a < 0x420000) return &l->small[0x200 | (a >> 11 & 0x1E0) | (a & 0x1F)];
	return NULL;
}
static uint8_t linkRead(uint32_t a) {
	const uint8_t* at = linkByte(a);
	return at ? *at : 0;
}
static void linkWrite(uint32_t a, uint8_t v) {
	uint8_t* at = linkByte(a);
	if (at) *at = v;
}
static uint8_t linkIn(enum H8Port port) {
	(void) port;
	return 0xFF;
}
static void linkOut(enum H8Port port, uint8_t data) {
	(void) port, (void) data;
}
static void linkRun(struct Psx* p) {
	struct Link* l = p->sys12->link;
	if (!l || !l->runs) return;
	machine = p;
	int64_t const to = (p->cycles - l->at) * 64 / 147;
	if (to > l->chip.clock) h8Run(&l->chip, &p->sys12->linkBus, to);
}
static bool linkHas(uint32_t a) {
	return (a >= 0x1F780000 && a < 0x1F790000) || (a >= 0x1F796000 && a < 0x1F796040) || (a >= 0x1F797000 && a < 0x1F797004);
}
static uint16_t* linkRegister(struct Link* l, uint32_t a) {
	return &l->registers[(a >> 1 & 31) | (a & 0x1000 ? 32 : 0)];
}
static uint16_t linkSharedRead(struct Psx* p, uint32_t a) {
	struct Link* l = p->sys12->link;
	linkRun(p);
	if (a >= 0x1F790000) return *linkRegister(l, a);
	return (uint16_t) (l->ram[a & 0xFFFE] << 8 | l->ram[(a & 0xFFFE) + 1]);
}
static void linkSharedWrite(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask) {
	struct Link* l = p->sys12->link;
	linkRun(p);
	if (a < 0x1F790000) {
		uint8_t* const to = &l->ram[a & 0xFFFE];
		if (mask & 0xFF00) to[0] = (uint8_t) (v >> 8);
		if (mask & 0xFF) to[1] = (uint8_t) v;
	} else if (a < 0x1F796004) {  // the first stops the chip, the second lets it go
		bool const runs = a & 2;
		if (runs && !l->runs) {
			h8Power(&l->chip, H8_3002);
			l->at = p->cycles;
		}
		l->runs = runs;
	} else {
		uint16_t* const to = linkRegister(l, a);
		*to = (uint16_t) ((*to & ~mask) | (v & mask));
	}
}

void sys12Run(struct Psx* p) {
	linkRun(p);
	if (p->sys12->cdxa) cdxaRun(p, p->sys12->cdxa);
	struct Sys12* s = p->sys12;
	machine = p;
	int64_t const to = (p->cycles - s->chipAt) / CHIP_CYCLE;
	if (s->jvs) jvsRun(s, to);
	else if (to > s->chip.clock) h8Run(&s->chip, &s->bus, to);
}
void sys12Vblank(struct Psx* p, bool in) {
	struct Sys12* s = p->sys12;
	if (in == s->vblank) return;
	sys12Run(p);
	s->vblank = in;
	h8Interrupt(&s->chip, VBLANK_PIN, in);
	h8Trigger(&s->chip, in);
}

// --- the PlayStation's side

static uint16_t romWord(const uint8_t* rom, uint32_t size, uint32_t at) {
	uint16_t v = 0xFFFF;
	if (at < size - 1) memcpy(&v, rom + at, 2);
	return v;
}

// The tag game's ROM board answers four pairs of questions, by MAME's notes
static uint16_t tagAnswer(const struct Sys12* s, unsigned word) {
	static const struct { uint32_t asked[2]; uint8_t word; uint16_t answer; } answers[] = {
		{ { 0x806D2C24, 0xD5545715 }, 0, 0x36E2 }, { { 0x804C2C84, 0xD5545615 }, 0, 0x2651 },
		{ { 0x2AABA8E6, 0x00820040 }, 1, 0x4186 }, { { 0x2AABA592, 0x01780544 }, 1, 0x3C7D },
	};
	if (s->askedCount != 2) return 0;
	for (size_t i = 0; i < sizeof answers / sizeof *answers; i++) {
		if (s->asked[0] == answers[i].asked[0] && s->asked[1] == answers[i].asked[1]) return word == answers[i].word ? answers[i].answer : 0;
	}
	return (s->asked[1] >> 16 & 0xFF) == 0xA9 ? 0x552E : 0;
}

uint16_t sys12Read(struct Psx* p, uint32_t a) {
	struct Sys12* s = p->sys12;
	if (s->tag) {
		if (a >= 0x1FB00000 && a < 0x1FB00004) return a & 2 ? 0 : 0x8000;
		if (a >= 0x1FB80000 && a < 0x1FB80004) return tagAnswer(s, a >> 1 & 1);
		if (a >= 0x1F700000 && a < 0x1F700004) {
			s->tagDma = true;
			return 0;
		}
	}
	if (s->link && linkHas(a)) return linkSharedRead(p, a);
	if (s->cdxa && cdxaHas(a)) return cdxaRead(p, s->cdxa, a);
	if (a >= 0x1FA00000) return s->banked ? romWord(s->banked, s->bankedSize, s->bank * WINDOW + (a & (WINDOW - 1))) : 0xFFFF;
	if (a >= 0x1F080000 && a < 0x1F084000) {
		sys12Run(p);
		return s->shared[(a & 0x3FFF) >> 1];
	}
	if (a >= 0x1F140000 && a < 0x1F141000) return namcoEepromRead(&s->eeprom, p->cycles, a >> 1);
	if (s->guns && a >= 0x1F780000 && a < 0x1F780010) {
		unsigned const n = a >> 1 & 7, at = (n >> 2) * 2;
		return (n & 3) == 0 ? s->gun[at] : (n & 3) == 1 ? 0 : (uint16_t) (s->gun[at + 1] + (n & 1));
	}
	if (s->log && a >= 0x1F000004) fprintf(stderr, "sys12: reads %08x at %08x\n", a, p->cpu.pc);
	return 0;  // (a game that writes a zero past the EEPROM's end waits for it to be there)
}

void sys12Write(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask) {
	struct Sys12* s = p->sys12;
	if (s->link && linkHas(a)) {
		linkSharedWrite(p, a, v, mask);
	} else if (s->cdxa && cdxaHas(a)) {
		cdxaWrite(p, s->cdxa, a, v, mask);
	} else if (a >= 0x1F080000 && a < 0x1F084000) {
		sys12Run(p);
		uint16_t* const to = &s->shared[(a & 0x3FFF) >> 1];
		*to = (uint16_t) ((*to & ~mask) | (v & mask));
	} else if (a >= 0x1F700000 && a < 0x1F710000) {
		s->dmaOffset = (a & 0xFFFE) | (uint32_t) v << 16;
	} else if (a == 0x1F000000) {
		// (some games' ROM boards take the bank in two parts: its place among the ROMs, and which of theirs)
		if (s->banks == BANK_WHOLE) s->bank = v;
		else if (v & 8) s->bank = (uint32_t) (v - 8) << 2;
		else s->bank = (s->bank & ~7u) | (v & 7);
	} else if (a >= 0x1F140000 && a < 0x1F141000) {
		if (mask & 0xFF) namcoEepromWrite(&s->eeprom, p->cycles, a >> 1, (uint8_t) v);
	} else if (s->tag && a >= 0x1FB00000 && a < 0x1FB00004) {
		unsigned const shift = a & 2 ? 16 : 0;
		s->tagOffset = shift ? s->tagOffset | (uint32_t) v << 16 : v;
		if (s->askedCount < 2) {
			s->asked[s->askedCount] = shift ? s->asked[s->askedCount] | (uint32_t) v << 16 : v;
			if (shift) s->askedCount++;
		}
	} else if (s->tag && a >= 0x1FB80000 && a < 0x1FB80004) {
		if (!(a & 2)) s->askedCount = 0;
	} else if (s->log && a != 0x1F000002 && (a & ~0x18003u) != 0x1F000000 && (a & ~7u) != 0x1F1BFF08 && !(s->guns && (a & ~3u) == 0x1F788000)) {
		fprintf(stderr, "sys12: writes %08x = %04x at %08x\n", a, v, p->cpu.pc);
	}
}

void sys12DmaStart(struct Psx* p) {
	struct Sys12* s = p->sys12;
	uint32_t const offset = s->tagDma ? s->tagOffset : s->dmaOffset;
	// (the program's own ROM by the offset's top bit, or by where the expansion bus is set to be)
	if (offset >> 31 || (p->memControl[0] & 0xFFFFFF) == 0x300000) {
		s->dmaFrom = s->program, s->dmaSize = s->programSize;
		s->dmaAt = offset & 0xFFFFFF;
	} else {
		s->dmaFrom = s->banked, s->dmaSize = s->banked ? s->bankedSize : 0;
		s->dmaAt = offset & 0x7FFFFFFF;
		if (!s->tagDma && s->banks == BANK_PARTS) s->dmaAt += s->bank * WINDOW;
	}
	if (s->log) fprintf(stderr, "sys12: DMA from %s %08x at %08x\n", s->dmaFrom == s->program ? "program" : "banks", s->dmaAt, p->cpu.pc);
	s->tagDma = false;
}
uint32_t sys12DmaWords(const struct Psx* p) {
	const struct Sys12* s = p->sys12;
	return s->dmaAt < s->dmaSize ? (s->dmaSize - s->dmaAt) / 4 : 0;
}
uint32_t sys12DmaWord(struct Psx* p) {
	struct Sys12* s = p->sys12;
	uint32_t v = 0xFFFFFFFF;
	if (s->dmaSize >= 4 && s->dmaAt <= s->dmaSize - 4) memcpy(&v, s->dmaFrom + s->dmaAt, 4);
	s->dmaAt += 4;
	return v;
}

void sys12Audio(struct Psx* p, int16_t* samples, int n) {
	struct Sys12* s = p->sys12;
	sys12Run(p);
	namcoVoicesTo(&s->voices, p->cycles);
	namcoVoicesMix(&s->voices, samples, n);
	if (s->cdxa) cdxaAudio(s->cdxa, samples, n);
}

void sys12Input(struct Psx* p, int player, uint32_t held) {
	struct Sys12* s = p->sys12;
	s->held[player & 3] = held;
	if (!s->jvs) return;
	static const char* const tags[3] = { "JVS_ANALOG_INPUT1", "JVS_ANALOG_INPUT2", "JVS_ANALOG_INPUT3" };
	s->jvs->system = (uint8_t) namcoPort("JVS_SYSTEM", 0, s->held, 0);
	s->jvs->players[0] = (uint16_t) namcoPort("JVS_PLAYER1", 0, s->held, 0);
	s->jvs->players[1] = (uint16_t) namcoPort("JVS_PLAYER2", 0, s->held, 0);
	for (int i = 0; i < 3; i++) s->jvs->analog[i] = (uint16_t) namcoPort(tags[i], 0, s->held, (uint32_t) s->analog[i + 1] << 6);
	jvsCoin(s->jvs, 0, namcoPort("JVS_COIN1", 0, s->held, 0) & 1);
	jvsCoin(s->jvs, 1, namcoPort("JVS_COIN2", 0, s->held, 0) & 1);
}
bool sys12HasGuns(const struct Psx* p) {
	return p->sys12->guns || p->sys12->rifle;
}
void sys12Analog(struct Psx* p, int channel, uint16_t value) {
	p->sys12->analog[channel & 3] = value & 0x3FF;
}
void sys12Gun(struct Psx* p, int player, float x, float y) {
	// (its counts from edge to edge, by MAME's notes)
	if (p->sys12->rifle) {
		if (player) return;
		p->sys12->analog[1] = (uint16_t) (0x7A + x * 0x240);
		p->sys12->analog[2] = (uint16_t) (0x1F + (1 - y) * 0x1BF);
		return;
	}
	p->sys12->gun[(player & 1) * 2] = (uint16_t) (0xDC + x * (0x387 - 0xDC));
	p->sys12->gun[(player & 1) * 2 + 1] = (uint16_t) (0x28 + y * (0x11B - 0x28));
}
void sys12Clock(struct Psx* p, int64_t now) {
	p->sys12->clockBase = now;
	p->sys12->clockAt = p->cycles;
}

void sys12Reset(struct Psx* p) {
	struct Sys12* s = p->sys12;
	machine = p;
	memset(s->shared, 0, sizeof s->shared);
	s->bank = s->dmaOffset = s->tagOffset = s->askedCount = 0;
	s->asked[0] = s->asked[1] = 0;
	s->tagDma = s->vblank = s->clockOn = false;
	s->clockLine = true;
	s->clockBit = 0;
	s->portA = 0, s->portB = 0x50;
	s->eeprom.busy = 0;
	s->chipAt = p->cycles;
	h8Power(&s->chip, H8_3002);
	if (s->link) memset(s->link, 0, sizeof *s->link);
	if (s->jvs) jvsReset(s->jvs);
	if (s->cdxa) cdxaReset(s->cdxa, p->cycles);
	namcoVoicesReset(&s->voices, p->cycles);
	// (the CPU boards of most games start with twelve bytes of the program in RAM, and it isn't known what puts them there)
	if (s->copies && s->programSize >= 0x2028C) memcpy(p->ram + 0x10000, s->program + 0x20280, 12);
}

bool sys12Start(struct Psx* p, char* problem, size_t size) {
	static const struct { const char* name; enum Banks banks; bool tag, guns; } sets[] = {
		{ "mdhorse", BANK_PARTS, false, false }, { "kaiunqz", BANK_PARTS, false, false }, { "golgo13", BANK_PARTS, false, false },
		{ "g13knd", BANK_PARTS, false, false }, { "truckk", BANK_PARTS, false, false }, { "sws2001", BANK_PARTS, false, false },
		{ "ujlnow", BANK_PARTS, false, false }, { "tektagt", BANK_WHOLE, true, false }, { "ptblank2", BANK_WHOLE, false, true },
		{ "gunbarl", BANK_WHOLE, false, true }, { "ghlpanic", BANK_WHOLE, false, true }, { "ohbakyuun", BANK_WHOLE, false, true },
	};
	const struct ArcMemory *program = arcMemory("maincpu:rom"), *banked = arcMemory("bankedroms"), *chip = arcMemory("sub"), *samples = arcMemory("c352");
	if (!program || !program->size || !chip || chip->size != 0x80000 || !samples || !samples->size) {
		snprintf(problem, size, "it has no program or sound");
		return false;
	}
	struct Sys12* s = calloc(1, sizeof *s);
	if (!s) return false;
	p->sys12 = s;
	p->board = p->boardHigh = true;
	for (size_t i = 0; i < sizeof sets / sizeof *sets; i++) {
		if (strncmp(arcGame.set->name, sets[i].name, strlen(sets[i].name))) continue;
		s->banks = sets[i].banks;
		s->tag = sets[i].tag;
		s->guns = sets[i].guns;
	}
	s->rifle = !strcmp(arcGame.set->machine, "golgo13");
	s->analog[2] = 0x200;  // (a wheel in its middle)
	s->copies = strcmp(arcGame.set->machine, "coh700") && strcmp(arcGame.set->machine, "aplarail") && strcmp(arcGame.set->machine, "technodr");
	s->program = program->data, s->programSize = program->size;
	if (banked && banked->size) s->banked = banked->data, s->bankedSize = banked->size;
	s->voices.samples = samples->data;
	s->voices.size = samples->size;
	memset(s->eeprom.data, 0xFF, sizeof s->eeprom.data);
	s->clockBase = 978307200;  // 2001: the frontend sets the real time
	s->bus = (struct H8Bus) {
		.rom = chip->data, .romMask = chip->size - 1, .read = chipRead, .write = chipWrite, .in = chipIn, .out = chipOut,
		.writeWord = chipWriteWord, .analog = chipAnalog, .clocked = serialClock, .sent = chipSent,
		.clockUp = { 147, 0 }, .clockDown = { 16, 0 },  // (the first line's clock is an eighth of 14.7456 MHz)
		.steady = chipSteady,  // (its waiting loops skipped: not with the JVS boards, below, whose line goes with its clock)
	};
	if (!strcmp(arcGame.set->machine, "kartduel")) {
		s->link = calloc(1, sizeof *s->link);
		if (!s->link) {
			sys12Stop(p);
			return false;
		}
		s->linkBus = (struct H8Bus) { .rom = s->link->ram, .romMask = 0xFFFF, .read = linkRead, .write = linkWrite, .in = linkIn, .out = linkOut };
	}
	bool const drives = !strcmp(arcGame.set->machine, "technodr"), rails = !strcmp(arcGame.set->machine, "aplarail");
	if (drives || rails) {
		s->jvs = calloc(1, sizeof *s->jvs);
		if (!s->jvs) {
			sys12Stop(p);
			return false;
		}
		s->jvs->bit = JVS_BIT;
		s->bus.steady = NULL;
		// (the H8's program has a list of the boards it takes)
		s->jvs->names[0] = drives ? "namco ltd.;EM I/O1-02;Ver2.00" : "namco ltd.;I/O CYBER LEAD;Ver1.03";
		if (drives) s->jvs->names[1] = "namco ltd.;EM Pri1-01;Ver2.00";
		s->jvs->log = getenv("PSX_ARCLOG") != NULL;
		// (the controls at rest, by MAME's notes)
		if (rails) s->analog[0] = 0x216;
		else s->analog[1] = 0x178, s->analog[2] = 0x1F8, s->analog[3] = 0x3B6;
	}
	if (!strcmp(arcGame.set->machine, "truckk")) s->analog[0] = 0x200, s->analog[1] = s->analog[2] = 0x3FF;
	if (!strcmp(arcGame.set->machine, "truckk") || !strcmp(arcGame.set->machine, "cdxa_pcb")) {
		s->cdxa = cdxaCreate(problem, size, getenv("PSX_ARCLOG") != NULL);
		if (!s->cdxa) {
			sys12Stop(p);
			return false;
		}
	}
	const struct ArcMemory* settings = arcMemory("at28c16");  // (some sets have what the board's EEPROM left the factory with)
	if (settings && settings->size == sizeof s->eeprom.data) memcpy(s->eeprom.data, settings->data, sizeof s->eeprom.data);
	s->log = getenv("PSX_ARCLOG") != NULL;
	spuSetBoard(p);
	psxBoardRom(p, program->data, program->size);
	psxRamMegabytes(p, 4);
	p->gpu.rowMask = 1023;  // (2 MB of VRAM; the software renderer at 1x draws it)
	p->softScale = 1;
	return true;
}

void sys12Stop(struct Psx* p) {
	if (!p->sys12) return;
	spuSetBoard(NULL);
	free(p->sys12->link);
	free(p->sys12->jvs);
	cdxaFree(p->sys12->cdxa);
	free(p->sys12);
	p->sys12 = NULL;
	p->board = p->boardHigh = false;
}

void sys12State(struct Psx* p, struct SaveState* s) {
	struct Sys12* b = p->sys12;
	STATE(s, b->chip);
	STATE(s, b->voices.chip);
	STATE(s, b->voices.at);
	STATE(s, b->eeprom.data);
	STATE(s, b->eeprom.busy);
	STATE(s, b->eeprom.last);
	STATE(s, b->shared);
	STATE(s, b->chipAt);
	STATE(s, b->bank);
	STATE(s, b->dmaOffset);
	STATE(s, b->asked);
	STATE(s, b->tagOffset);
	STATE(s, b->askedCount);
	STATE(s, b->tagDma);
	STATE(s, b->portA);
	STATE(s, b->portB);
	STATE(s, b->vblank);
	STATE(s, b->clockOn);
	STATE(s, b->clockLine);
	STATE(s, b->clockBit);
	STATE(s, b->analog);
	STATE(s, b->clockRegs);
	STATE(s, b->clockBase);
	STATE(s, b->clockAt);
	if (b->link) {
		STATE(s, b->link->chip);
		STATE(s, b->link->at);
		STATE(s, b->link->ram);
		STATE(s, b->link->small);
		STATE(s, b->link->registers);
		STATE(s, b->link->runs);
	}
	if (b->jvs) jvsState(b->jvs, s);
	if (b->cdxa) cdxaState(p, b->cdxa, s);
	namcoVoicesKept(&b->voices, s);
	if (!s->load || !s->data) return;
	STATE_BOOLS(&b->tagDma, &b->vblank, &b->clockOn, &b->clockLine);
	h8Loaded(&b->chip, H8_3002);
	if (b->jvs) jvsLoaded(b->jvs, b->chip.clock);
	if (b->link) {
		STATE_BOOLS(&b->link->runs);
		h8Loaded(&b->link->chip, H8_3002);
		b->link->at = p->cycles - stateClamp(p->cycles - b->link->at, 0, (int64_t) 1 << 56);
	}
	namcoVoicesLoaded(&b->voices, p->cycles);
	namcoEepromLoaded(&b->eeprom, p->cycles);
	b->chipAt = p->cycles - stateClamp(p->cycles - b->chipAt, 0, (int64_t) 1 << 56);
	b->bank &= 0x3FFFF;
	if (b->askedCount > 2) b->askedCount = 0;
	if (b->clockBit > CLOCK_BITS) b->clockBit = CLOCK_BITS;
	b->clockBase = stateClamp(b->clockBase, 0, (int64_t) 1 << 36);
	b->clockAt = stateClamp(b->clockAt, 0, p->cycles);
}

int64_t sys12SettingsDirty(const struct Psx* p) {
	return namcoEepromDirty(&p->sys12->eeprom, p->cycles);
}
bool sys12SaveSettings(struct Psx* p, const char* path) {
	return namcoEepromSave(&p->sys12->eeprom, "NS12SET", path);
}
bool sys12LoadSettings(struct Psx* p, const char* path) {
	return namcoEepromLoad(&p->sys12->eeprom, "NS12SET", path);
}

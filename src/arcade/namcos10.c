/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/namcos10.h"

#include "arcade/atapi.h"
#include "arcade/files.h"
#include "arcade/flash.h"
#include "arcade/pdrive.h"
#include "arcade/namco.h"
#include "arcade/ns10crypt.h"
#include "arcade/ns10mp3.h"
#include "arcade/sets.h"
#include "arcade/sys573.h"
#include "arcade/tmp95c061.h"
#include "h8300h.h"
#include "psx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// What the board does is from MAME's notes (src/mame/namco/namcos10.cpp, by smf, windyfairy and others)

enum {
	SECOND = 33868800, TICK = SECOND / 100,
	TABLE_SIZE = 0x100000,                       // the RAM where a game keeps which blocks stand in for bad ones
	CHIPS = 16, PAGE = 528, PAGE_DATA = 512, BLOCK_PAGES = 32,
	NAND_SETTINGS = BLOCK_PAGES * PAGE,          // block 1 of the first chip, the only one that can be written
	FLASH_SIZE = 0x800000, FLASH_BLOCK = 0x20000, FLASH_SETTINGS = 0x40000,  // (and on the earlier ROM board)
	EXTRA_RAM = 0x8000, EXTRA_LOW = 0x3000,
	COIN_PART = SECOND / 40, WATCHDOG_TIME = 3 * SECOND, HOPPER_PART = SECOND / 10,
	INT_EXTRA = 1 << 1, INT_DRIVE = 1 << 2, INT_TICK = 1 << 3,
};

enum NandMode { NAND_IDLE, NAND_READS, NAND_PROGRAMS, NAND_ERASES, NAND_STATUS, NAND_NAMES };
struct Nand {                // a chip of 512 + 16 byte pages, 32 of them a block
	uint32_t page;
	uint16_t byte;
	uint8_t mode, given;     // how many bytes of the address have come
	uint8_t part;            // which part of a page the next one's first byte is in: 0 or 1, or 2 for the 16 after them
};

struct Hopper {              // pays medals while its motor runs: its line goes up and down for each
	int64_t next;
	bool motor, line;
};
// The board with more inputs and a processor of its own, whose program the game puts in the memory they share: a TMP95C061
// (EXIO), or for medal games an H8/3007 (MGEXIO), whose memory a battery keeps
struct Extra {
	struct Tmp95 mcu;
	struct H8 h8;
	int64_t at;                 // the CPU's cycle at the processor's cycle 0
	int64_t coinAt[2];          // when each coin went in, 0 for none
	struct Hopper hoppers[3];
	uint8_t ram[EXTRA_RAM], low[EXTRA_LOW];
	uint16_t control, bus;
	bool runs, alive;
	uint8_t outB;
};

// The boxing games' pad, which a solenoid stands up and a punch knocks down. Sensors at its foot, half way and at its
// top tell the game where it is, and it measures the punch by the time between them.
struct PunchPad {
	int32_t at;        // 0 down, PAD_TOP up
	int32_t speed;     // what it moves in a tick of 64 cycles
	int64_t movedAt;
	uint32_t held;     // the punch buttons, as last seen
	bool lifts;        // the solenoid is on
};
enum { PAD_TOP = 1 << 24, PAD_TICK = 64 };

// The football game's trackballs, a unit on the input board's serial line: what's sent and answered are ten bytes, and an
// answer has how far each of the four balls has rolled across and up, as counts of 8 bits that go around.
enum { BALL_PACKET = 10 };
struct Balls {
	uint8_t got[BALL_PACKET], answer[BALL_PACKET];
	uint8_t gotten, left;
	uint8_t rolled[8];
};

struct Sys10 {
	struct Atapi drive;
	struct Extra extra;
	struct Nand nand[CHIPS];
	struct Flash flash;
	struct Ns10Cipher cipher;
	uint8_t table[TABLE_SIZE];
	uint8_t programs[PAGE];  // what goes into the page that's being written
	int64_t fedAt;  // when the watchdog last was, 0 before the program's first time
	int64_t tickAt;
	uint16_t ints, control, chip, order;
	uint8_t bank;
	bool direct;             // the bank is read as the ROM board gives it, not as the flash chip answers
	bool driveIrq;
	uint8_t nameBit, nameByte;
	uint8_t i2cBit;          // which bit of a byte is going to the serial device
	bool i2cClock, i2cData, i2cOn, i2cAnswers;
	uint32_t held[4];
	uint32_t aim[2][2];
	uint16_t analog[8];
	bool coins[2];
	// Not in the state:
	const uint8_t* chips[CHIPS];
	const uint8_t *flashData, *data;
	uint32_t dataSize;
	int count;
	bool big;                // chips of 32 MB, which go on to the next page by themselves
	enum Ns10Io io;
	uint8_t extraName;
	struct Tmp95Bus mcuBus;
	struct H8Bus h8Bus;
	uint8_t* settings;       // where in the first chip a game keeps its own
	uint32_t settingsSize;
	bool dirty;
	int64_t dirtyAt;
	bool log, sticks, scope;  // (sticks and a rifle's scope: how a game is aimed)
	struct Ns10Mp3* mp3;     // the ROM board with music
	bool punches;            // a boxing game, with the pad below
	struct PunchPad pad;
	bool rolls;              // the football game, with the balls below
	struct PDrive* motor;    // the motor board on the input board's JVS line, for the game that has it
	uint32_t motorHeld;      // (its punch buttons, as last seen)
	struct Balls balls;
};

// (the processors' calls have no argument for whose they are: the one board there is)
static struct Psx* owner;

static void touched(struct Psx* p) {
	p->sys10->dirty = true;
	p->sys10->dirtyAt = p->cycles;
}

// --- the ROM board's flash chips

static void nandCommand(struct Psx* p, uint8_t v) {
	struct Sys10* const s = p->sys10;
	if (s->chip >= s->count) return;
	struct Nand* const n = &s->nand[s->chip];
	uint8_t const was = n->mode;
	n->given = 0;
	switch (v) {
	case 0x00: case 0x01: case 0x50:
		n->mode = NAND_READS;
		n->part = v == 0x50 ? 2 : v;
		break;
	case 0x80:
		n->mode = NAND_PROGRAMS;
		memset(s->programs, 0xFF, sizeof s->programs);
		break;
	case 0x60: n->mode = NAND_ERASES, n->page = 0; break;
	case 0x70: n->mode = NAND_STATUS; break;
	case 0x90: n->mode = NAND_NAMES; break;
	case 0x10: case 0xD0: {
		n->mode = NAND_IDLE;
		if (was != (v == 0x10 ? NAND_PROGRAMS : NAND_ERASES) || s->chip || n->page / BLOCK_PAGES != 1) break;
		if (v == 0xD0) memset(s->settings, 0xFF, s->settingsSize);
		else for (int i = 0; i < PAGE; i++) s->settings[n->page % BLOCK_PAGES * PAGE + i] &= s->programs[i];
		touched(p);
		break;
	}
	case 0xFF: n->part = 0; n->mode = NAND_IDLE; break;
	default:
		n->mode = NAND_IDLE;
		if (s->log) fprintf(stderr, "sys10: flash command %02x at %08x\n", v, p->cpu.pc);
	}
}
static void nandAddress(struct Sys10* s, uint8_t v) {
	if (s->chip >= s->count) return;
	struct Nand* const n = &s->nand[s->chip];
	bool const erases = n->mode == NAND_ERASES;
	if (n->mode == NAND_NAMES) n->byte = v;
	if (n->mode != NAND_READS && n->mode != NAND_PROGRAMS && !erases) return;
	if (!n->given && !erases) {
		n->page = 0;
		n->byte = n->part == 2 ? PAGE_DATA + (v & 15) : v + n->part * 256;
		if (n->part == 1) n->part = 0;
	} else if (n->given < 3 - erases) {
		int const shift = (n->given - !erases) * 8;
		n->page = (n->page & ~(0xFFu << shift)) | (uint32_t) v << shift;
	}
	if (n->given < 3) n->given++;
}
static uint8_t nandByte(struct Sys10* s, struct Nand* n) {
	switch (n->mode) {
	case NAND_READS: {
		uint32_t const pages = s->big ? 65536 : 32768;
		uint8_t const v = n->byte < PAGE && n->page < pages ? s->chips[s->chip][n->page * PAGE + n->byte] : 0xFF;
		if (n->byte < PAGE) n->byte++;
		if (n->byte == PAGE && s->big) n->byte = n->part == 2 ? PAGE_DATA : 0, n->page = (n->page + 1) & (pages - 1);
		return v;
	}
	case NAND_STATUS: return 0xC0;
	case NAND_NAMES: {
		unsigned const at = n->byte < 2 ? n->byte++ : 2;
		return at == 0 ? 0xEC : at == 1 ? (s->big ? 0x75 : 0x73) : 0;
	}
	}
	return 0;
}
static uint16_t nandWord(struct Sys10* s) {
	if (s->chip >= s->count) return 0xFFFF;
	struct Nand* const n = &s->nand[s->chip];
	uint32_t const block = n->page / BLOCK_PAGES;
	uint16_t v = (uint16_t) (nandByte(s, n) << 8);
	v |= nandByte(s, n);
	if (s->cipher.stream.active) return ns10Word(&s->cipher, v);
	return !s->chip && block < 2 ? v : ns10Order(&s->cipher, v ^ s->order);  // (the bad blocks and the settings are as they are)
}
static void nandGive(struct Sys10* s, uint8_t v) {
	if (s->chip >= s->count) return;
	struct Nand* const n = &s->nand[s->chip];
	if (n->mode == NAND_PROGRAMS && n->byte < PAGE) s->programs[n->byte++] = v;
}

// The earlier ROM board: a flash chip for the program and mask ROMs for the rest, in banks of 2 MB
static uint16_t bankWord(struct Psx* p, uint32_t at) {
	struct Sys10* const s = p->sys10;
	uint32_t const from = (s->bank & 15) * 0x200000u + at;
	if (!s->direct) return flashRead(&s->flash, p->cycles, from);
	const uint8_t* const rom = s->bank < 16 ? s->flashData : s->data;
	uint32_t const size = s->bank < 16 ? FLASH_SIZE : s->dataSize;
	uint16_t const v = from + 1 < size ? (uint16_t) (rom[from] | rom[from + 1] << 8) : 0xFFFF;
	if (s->cipher.stream.active) return ns10Word(&s->cipher, v);
	return s->bank < 16 ? ns10Order(&s->cipher, v ^ 0xAAAA) : v;
}

static void cipherSwitch(struct Sys10* s, uint16_t v) {
	if (v & 0x8000) ns10Begin(&s->cipher, v & 15);
	else s->cipher.stream.active = false;
}

// --- the input boards

static void extraTo(struct Psx* p);

static uint16_t mcuAnalog(unsigned channel) {
	static const char* const tags[8] = { "EXIO_ANALOG1", "EXIO_ANALOG2", "EXIO_ANALOG3", "EXIO_ANALOG4", "EXIO_ANALOG5", "EXIO_ANALOG6", "EXIO_ANALOG7", "EXIO_ANALOG8" };
	const struct Sys10* const s = owner->sys10;
	if (channel > 1) return 0;
	unsigned const n = (s->extra.mcu.reg[TMP95_P7] & 3u) * 2 + channel;  // (a switch chooses which two it sees)
	return s->sticks ? s->analog[n] : (uint16_t) namcoPort(tags[n], 0, s->held, 0);
}

static void ballsSent(uint8_t v) {
	struct Balls* const b = &owner->sys10->balls;
	if (!b->gotten && v != 0xB1 && v != 0xF0 && v != 0xA0) return;
	b->got[b->gotten++] = v;
	if (b->gotten < BALL_PACKET) return;
	b->gotten = 0;
	memcpy(b->answer, b->got, sizeof b->answer);  // (a test's comes back as it is)
	if (b->got[0] == 0xB1) {
		uint8_t sum = 0;
		memcpy(b->answer + 1, b->rolled, sizeof b->rolled);
		for (int i = 0; i < BALL_PACKET - 1; i++) sum = (uint8_t) (sum + b->answer[i]);
		b->answer[BALL_PACKET - 1] = sum;
	}
	b->left = BALL_PACKET;
}
static void motorTo(void) {  // the motor board brought up to the input board's processor
	struct Sys10* const s = owner->sys10;
	int64_t const cycle = s->extra.at + s->extra.mcu.clock * 49 / 32;
	if (cycle > s->motor->at) pdriveRun(s->motor, (cycle - s->motor->at) * 64 / 147);
}
// The punch buttons, the hardest first: how long the pad then takes past a sensor, in the board's units of 512 of its
// clocks. The game scores 1500000 over that, in tenths of a kg, and takes 300 or less as no punch: about 200, 130 and 70 kg
static void motorPunch(struct Psx* p, uint32_t held) {
	struct Sys10* const s = p->sys10;
	static const uint32_t buttons[3] = { SYS573_BUTTON1, SYS573_BUTTON2, SYS573_BUTTON3 };
	static const uint16_t units[3] = { 750, 1150, 1500 };
	extraTo(p);
	for (int i = 0; i < 3; i++) if (held & ~s->motorHeld & buttons[i]) {
		pdrivePunch(s->motor, PDRIVE_FLAG * 256 * PDRIVE_TICK / (units[i] * 512));
		break;
	}
	s->motorHeld = held;
}
static void driveSent(uint8_t v) {
	motorTo();
	pdriveSend(owner->sys10->motor, v);
}
static uint16_t driveAnswer(void) {
	motorTo();
	return pdriveTake(owner->sys10->motor);
}
static uint16_t ballsAnswer(void) {
	struct Balls* const b = &owner->sys10->balls;
	return b->left ? 0x100 | b->answer[BALL_PACKET - b->left--] : 0;
}
void sys10Roll(struct Psx* p, int player, int x, int y) {
	uint8_t* const at = &p->sys10->balls.rolled[(player & 3) * 2];
	extraTo(p);
	at[0] = (uint8_t) (at[0] + x);
	at[1] = (uint8_t) (at[1] + y);
}
bool sys10HasBalls(const struct Psx* p) {
	return p->sys10->rolls;
}
// Its IN1: the players on the left and on the right each have three buttons to pick with
static uint32_t ballsButtons(const struct Sys10* s) {
	static const uint32_t switches = SYS573_START | SYS573_COIN | SYS573_SERVICE | SYS573_TEST;
	uint32_t const held[4] = { s->held[0] & switches, s->held[1] & switches, s->held[2] & switches, s->held[3] & switches };
	uint32_t const left = s->held[0] | s->held[1], right = s->held[2] | s->held[3];
	uint32_t v = namcoPort("IN1", 0xFFFFFFFF, held, 0);
	if (left & SYS573_BUTTON5) v &= ~0x0002u;
	if (left & SYS573_BUTTON6) v &= ~0x0200u;
	if (left & SYS573_BUTTON3) v &= ~0x0080u;
	if (right & SYS573_BUTTON5) v &= ~0x0001u;
	if (right & SYS573_BUTTON6) v &= ~0x0100u;
	if (right & SYS573_BUTTON3) v &= ~0x8000u;
	if (s->held[0] & SYS573_DOWN) v &= ~0x0004u;
	if (s->held[0] & SYS573_UP) v &= ~0x0008u;
	if (s->held[0] & SYS573_BUTTON4) v &= ~0x0010u;
	return v;
}

static int64_t h8Now(const struct Extra* e) {
	return e->at + e->h8.clock * 147 / 64;  // (14.7456 MHz)
}
static uint8_t h8Read(uint32_t a) {
	return a < 0x80000 ? owner->sys10->extra.ram[a & (EXTRA_RAM - 1)] : 0;
}
static void h8Write(uint32_t a, uint8_t v) {
	if (a == 0x60000) {  // its answer to what the game asked: the game is interrupted in turn
		h8Interrupt(&owner->sys10->extra.h8, 0, false);
		owner->sys10->ints |= INT_EXTRA;
		psxIrq(owner, IRQ_LIGHTPEN);
		return;
	}
	uint8_t* const to = &owner->sys10->extra.ram[a & (EXTRA_RAM - 1)];
	if (a >= 0x80000 || *to == v) return;
	*to = v;
	touched(owner);
}
static void hopperRun(struct Hopper* h, int64_t now) {
	while (h->next && now >= h->next) {
		bool const goes = h->motor;
		h->line = !h->line;
		h->next = goes ? h->next + HOPPER_PART : 0;
	}
}
static void hopperMotor(struct Hopper* h, int64_t now, bool on) {
	hopperRun(h, now);
	if (on && !h->motor) h->next = now + HOPPER_PART, h->line = false;
	else if (!on && h->motor && !h->line) h->next = 0;  // (one that's on its way still falls)
	h->motor = on;
}
static uint8_t h8In(enum H8Port port) {
	struct Sys10* const s = owner->sys10;
	struct Extra* const e = &s->extra;
	int64_t const now = h8Now(e);
	switch (port) {
	case H8_P4: return (uint8_t) (~e->outB >> 6 & 3);  // the flaps' sensors
	case H8_P7: return (uint8_t) namcoPort("MGEXIO_SENSOR", 0xFF, s->held, 0);
	case H8_PA: {
		uint8_t v = 0x0F;
		if (now / (SECOND / 2) & 1) v |= 0x80;  // the pusher's motor always turns: its cam opens and closes a switch
		for (int i = 0; i < 2; i++) if (e->coinAt[i]) {  // a coin goes by one sensor and then the other
			int64_t const since = now - e->coinAt[i];
			if (since >= 2 * COIN_PART) e->coinAt[i] = 0;
			else if (since >= 0) v ^= (uint8_t) (1 << (2 * i + (since >= COIN_PART)));
		}
		for (int i = 0; i < 3; i++) {
			hopperRun(&e->hoppers[i], now);
			v |= (uint8_t) (e->hoppers[i].line << (4 + i));
		}
		return v;
	}
	default: return 0;
	}
}
static void h8Out(enum H8Port port, uint8_t v) {
	struct Extra* const e = &owner->sys10->extra;
	if (port != H8_PB) return;
	static const uint8_t motors[3] = { 1, 2, 16 };
	for (int i = 0; i < 3; i++) hopperMotor(&e->hoppers[i], h8Now(e), v & motors[i]);
	e->outB = v;
}

// Its processor brought up to now
static void extraTo(struct Psx* p) {
	struct Sys10* const s = p->sys10;
	struct Extra* const e = &s->extra;
	if (s->motor && p->cycles > s->motor->at) pdriveRun(s->motor, (p->cycles - s->motor->at) * 64 / 147);  // (14.7456 MHz)
	if (!e->runs || p->cycles <= e->at) return;
	if (s->io == NS10_EXIO) {
		tmp95Run(&e->mcu, &s->mcuBus, (p->cycles - e->at) * 32 / 49);  // (22.1184 MHz)
		if (e->mcu.reg[TMP95_P8]) e->alive = true;
	} else {
		if (!e->alive) {
			e->alive = true;
			h8Power(&e->h8, H8_3007_SMALL);
			if (e->control & 2) h8Interrupt(&e->h8, 0, true);
		}
		h8Run(&e->h8, &s->h8Bus, (p->cycles - e->at) * 64 / 147);
	}
}
static void extraSwitch(struct Psx* p, uint16_t v) {
	struct Sys10* const s = p->sys10;
	struct Extra* const e = &s->extra;
	bool const on = v & 1, was = e->control & 1;
	if (on && was && e->alive && s->io == NS10_MGEXIO && (v & ~e->control & 2)) h8Interrupt(&e->h8, 0, true);  // (some games ask it now and then whether it still runs)
	e->control = v;
	if (on == was) return;
	e->runs = on;
	e->alive = false;
	e->at = p->cycles;
	if (on && s->io == NS10_EXIO) tmp95Power(&e->mcu, &s->mcuBus);
	if (on && s->io == NS10_MGEXIO) e->at += SECOND / 5;  // (its start-up time: some games miss an answer that comes within 40 ms, all take 100 to 400)
}

// --- the drive, the clock and the serial device

static void driveMoved(struct Psx* p) {
	struct Sys10* const s = p->sys10;
	bool const irq = s->drive.irq && !(s->drive.control & 2);
	if (irq && !s->driveIrq) {
		s->ints |= INT_DRIVE;
		psxIrq(p, IRQ_LIGHTPEN);
	} else if (!irq && s->driveIrq) {
		s->ints &= (uint16_t) ~INT_DRIVE;
	}
	s->driveIrq = irq;
	if (s->drive.due) psxSchedule(p, s->drive.due);
}
void sys10Run(struct Psx* p) {
	struct Sys10* const s = p->sys10;
	while (p->cycles >= s->tickAt) {
		s->tickAt += TICK;
		s->ints |= INT_TICK;
		psxIrq(p, IRQ_LIGHTPEN);
	}
	psxSchedule(p, s->tickAt);
	extraTo(p);
	atapiRun(&s->drive, p->cycles);
	driveMoved(p);
	sys10DmaPump(p);
}

// (nobody has seen what is there: it takes every byte)
static void i2cLines(struct Sys10* s, bool clock, bool data) {
	if (clock && s->i2cClock && data != s->i2cData) {
		s->i2cOn = !data;  // a start, or a stop
		s->i2cBit = 0;
		s->i2cAnswers = false;
	} else if (s->i2cOn && !clock && s->i2cClock) {
		if (s->i2cAnswers) s->i2cAnswers = false, s->i2cBit = 0;
		else if (s->i2cBit == 8) s->i2cAnswers = true;
	} else if (s->i2cOn && clock && !s->i2cClock && s->i2cBit < 8) {
		s->i2cBit++;
	}
	s->i2cClock = clock, s->i2cData = data;
}

// --- DMA

bool sys10DmaFromDrive(const struct Psx* p) {
	const struct Atapi* const d = &p->sys10->drive;
	return atapiHasData(d) || ((d->feature & 1) && d->due);
}
uint32_t sys10DmaWord(struct Psx* p) {
	if (!p->sys10->count) return 0xFFFFFFFF;
	uint32_t const low = nandWord(p->sys10);
	return low | (uint32_t) nandWord(p->sys10) << 16;
}
void sys10DmaPump(struct Psx* p) {
	struct Atapi* const drive = &p->sys10->drive;
	struct Dma* const d = &p->dma;
	uint32_t moved = 0;
	for (; d->remaining[5] && atapiHasData(drive); moved++, d->remaining[5]--) {
		uint32_t v = atapiRead(drive, p->cycles, 0, false);
		v |= (uint32_t) atapiRead(drive, p->cycles, 0, false) << 16;
		dmaBoardWrite(p, d->cursor[5], v);
		d->cursor[5] += d->chcr[5] & 2 ? -4 : 4;
	}
	if (!moved) return;
	int64_t const took = (int64_t) moved * 40;
	if (drive->due) drive->due += took;  // (it goes on once its data is out)
	if (!d->remaining[5]) {
		if (d->chcr[5] & 0x600) d->madr[5] = d->cursor[5] & 0xFFFFFF;
		d->doneAt[5] = p->cycles + took;
		psxSchedule(p, d->doneAt[5]);
	}
	driveMoved(p);
}

// --- the bus

static uint16_t half(uint32_t v, uint32_t a) {
	return (uint16_t) (a & 2 ? v >> 16 : v);
}

static uint16_t extraRead(struct Psx* p, uint32_t a) {
	struct Sys10* const s = p->sys10;
	uint32_t const at = a & 0x1FFFFC;
	{ static int lg = -1; if (lg < 0) lg = getenv("PSX_SIOLOG") != NULL; if (lg) fprintf(stderr, "extra: read %08x at %08x\n", a, p->cpu.pc); }
	if (s->io == NS10_NO_IO || s->io == NS10_EXFINAL) return 0;
	if (a < 0x1FE10000) {
		extraTo(p);
		return s->extra.ram[(a & 0xFFFF) >> 1];
	}
	switch (at) {
	case 0x10000: return a & 2 ? 0 : s->extra.control;
	case 0x18000: return s->extra.bus == 1 && !(a & 2) ? 2 : 0;
	case 0x28000:
		extraTo(p);
		return !s->extra.alive || a & 2 ? 0 : s->io == NS10_EXIO ? 0x0101 : 2;
	}
	if (s->io == NS10_EXIO) {
		if (at == 0x50000) return half(namcoPort("EXIO_IN1", 0xFFFFFFFF, s->held, 0), a);
		if (at == 0x58000) return half(namcoPort("EXIO_IN2", 0xFFFFFFFF, s->held, 0), a);
		if (at >= 0x80000 && at < 0xC0000 && !(at & 0x7FFF) && !(a & 2)) {
			unsigned const which = at >> 15 & 7;
			uint32_t const v = which < 4 ? s->aim[0][which / 2] : s->aim[1][which / 2 - 2];
			return (uint16_t) (which & 1 ? v >> 6 : v & 0x3F);
		}
	}
	return 0;
}
static void extraWrite(struct Psx* p, uint32_t a, uint16_t v) {
	struct Sys10* const s = p->sys10;
	{ static int lg = -1; if (lg < 0) lg = getenv("PSX_SIOLOG") != NULL; if (lg) fprintf(stderr, "extra: write %08x = %04x at %08x\n", a, v, p->cpu.pc); }
	extraTo(p);
	if (a < 0x1FE10000) {
		uint8_t* const to = &s->extra.ram[(a & 0xFFFF) >> 1];
		if (s->io == NS10_MGEXIO && *to != (uint8_t) v) touched(p);
		*to = (uint8_t) v;
	} else if ((a & 0x1FFFFE) == 0x10000) {
		extraSwitch(p, v);
	} else if ((a & 0x1FFFFE) == 0x18000) {
		s->extra.bus = v;
	}
}

static uint16_t nameRead(struct Sys10* s) {
	uint16_t const v = s->nameByte >= 32 || (s->extraName >> s->nameBit & 1) ? 3 : 0;
	if (s->nameBit) s->nameBit--;
	else if (s->nameByte < 32) s->nameBit = 7, s->nameByte++;
	return v;
}

// How long a full swing takes, in ms: rising, and by each punch button, the hardest first (about 180, 120 and 76 kgw)
enum { PAD_RISES = 250 };
static const uint8_t punches[3] = { 130, 160, 200 };

static int32_t padSpeed(int ms) {
	return (int32_t) ((int64_t) PAD_TOP * PAD_TICK * 1000 / ((int64_t) CPU_HZ * ms));
}
static void padTo(struct Psx* p) {
	struct PunchPad* const d = &p->sys10->pad;
	int64_t const ticks = (p->cycles - d->movedAt) / PAD_TICK;
	d->movedAt += ticks * PAD_TICK;
	int64_t const at = d->at + (ticks > PAD_TOP ? PAD_TOP : ticks) * d->speed;
	d->at = (int32_t) (at < 0 ? 0 : at > PAD_TOP ? PAD_TOP : at);
	if (!d->at || d->at == PAD_TOP) d->speed = 0;
}
static void padLift(struct Psx* p, bool on) {
	struct PunchPad* const d = &p->sys10->pad;
	padTo(p);
	if (on && !d->lifts) d->speed = padSpeed(PAD_RISES);
	if (on != d->lifts && p->sys10->log) fprintf(stderr, "sys10: pad's solenoid %d at frame time %.2f s\n", on, (double) p->cycles / CPU_HZ);
	d->lifts = on;
}
static void padPunch(struct Psx* p, uint32_t held) {
	struct PunchPad* const d = &p->sys10->pad;
	static const uint32_t buttons[3] = { SYS573_BUTTON1, SYS573_BUTTON2, SYS573_BUTTON3 };
	padTo(p);
	for (int i = 0; i < 3; i++) if (held & ~d->held & buttons[i] && d->at) {
		d->speed = -padSpeed(punches[i]);
		break;
	}
	d->held = held;
}
// Its sensors as IN1 has them, and the player standing in front of it with nothing in its way
static uint32_t padSensors(struct Psx* p) {
	struct PunchPad* const d = &p->sys10->pad;
	padTo(p);
	int const part = d->at / (PAD_TOP / 16);
	return 0x10u | (part < 1 ? 2 : 0) | (part >= 6 && part < 10 ? 4 : 0) | (part >= 15 ? 8 : 0);
}

uint16_t sys10Read(struct Psx* p, uint32_t a) {
	struct Sys10* const s = p->sys10;
	if (s->mp3 && a >= 0x1F300000 && a < 0x1F340000) return ns10Mp3Read(s->mp3, p->cycles, a);
	if (a >= 0x1FE00000) return extraRead(p, a);
	if (a >= 0x1F500000 && a < 0x1F600000 && !s->flashData) {
		uint32_t const at = a & (TABLE_SIZE - 2);
		return (uint16_t) (s->table[at] | s->table[at + 1] << 8);
	}
	if (s->flashData) {
		if (a >= 0x1F400000 && a < 0x1F600000) return bankWord(p, a - 0x1F400000);
		if (a >= 0x1FB40000 && a < 0x1FB60000) {
			s->direct = true;
			return 0;
		}
	} else {
		switch (a) {
		case 0x1F400000: return 0;  // (a chip is never busy)
		case 0x1F450000: return nandWord(s);
		case 0x1F470000: return s->control;
		}
	}
	if (a >= 0x1FBC0000 && a < 0x1FBC0010) {
		uint16_t const v = atapiRead(&s->drive, p->cycles, a >> 1 & 7, false);
		driveMoved(p);
		return v;
	}
	switch (a) {
	case 0x1FBA0000: return (uint16_t) namcoPort("SYSTEM", 0xFFFF, s->held, 0);
	case 0x1FBA0002: return nameRead(s);
	case 0x1FBA0004: case 0x1FBA0006:
		if (s->rolls) return half(ballsButtons(s), a);
		if (s->punches) {
			uint32_t const selects = s->held[0] & (SYS573_LEFT | SYS573_RIGHT) ? 0x8000 : 0;
			return half((namcoPort("IN1", 0xFFFFFFFF, s->held, 0) & ~(0x701Eu | selects)) | padSensors(p), a);
		}
		return half(namcoPort("IN1", 0xFFFFFFFF, s->held, 0), a);
	case 0x1FBA0008: return s->i2cClock;
	case 0x1FBA000A: return s->i2cData && !s->i2cAnswers;
	case 0x1FBA001A: return s->ints;
	}
	if (a >= 0x1FBF0000 && a < 0x1FBF0010) return 1;
	if (s->log && (a & ~3u) != 0x1FB60000) fprintf(stderr, "sys10: read %08x at %08x\n", a, p->cpu.pc);
	return 0;
}

void sys10Write(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask) {
	struct Sys10* const s = p->sys10;
	if (s->mp3 && a >= 0x1F300000 && a < 0x1F340000) {
		ns10Mp3Write(s->mp3, p->cycles, a, v, mask);
		return;
	}
	if (a >= 0x1FE00000) {
		extraWrite(p, a, v);
		return;
	}
	if (a >= 0x1F500000 && a < 0x1F600000 && !s->flashData) {
		uint32_t const at = a & (TABLE_SIZE - 2);
		if (mask & 0xFF) s->table[at] = (uint8_t) v;
		if (mask & 0xFF00) s->table[at + 1] = (uint8_t) (v >> 8);
		return;
	}
	if (a == 0x1F300000 || (a == 0x1F380000 && !s->flashData)) {
		cipherSwitch(s, v);
		return;
	}
	if (s->flashData) {
		if (a >= 0x1F400000 && a < 0x1F600000) {
			if (s->direct) return;
			uint32_t const at = s->bank * 0x200000u + (a - 0x1F400000);
			// (only the games' settings may change)
			bool const kept = at - FLASH_SETTINGS < FLASH_BLOCK, changes = flashWrites(&s->flash);
			if (changes && !kept) flashReset(&s->flash);
			else if (flashWrite(&s->flash, p->cycles, at, v, p->mode == MODE_EXACT)) touched(p);
			return;
		}
		if (a >= 0x1FB40000 && a < 0x1FB60000) {
			s->bank = (a - 0x1FB40000) >> 1 & 31;
			s->direct = s->bank >= 16;
			return;
		}
	} else {
		bool const low = mask & 0xFF;
		switch (a) {
		case 0x1F410000: if (low) nandCommand(p, (uint8_t) v); return;
		case 0x1F420000: case 0x1F430000: case 0x1F440000: if (low) nandAddress(s, (uint8_t) v); return;
		case 0x1F450000: nandGive(s, (uint8_t) (v >> 8)), nandGive(s, (uint8_t) v); return;
		case 0x1F460000: if (!(s->control & 4)) s->chip = v; return;
		case 0x1F468000: s->order = (uint16_t) (v << 8 | v >> 8); return;
		case 0x1F470000: s->control = v; return;
		case 0x1F478000: if (s->punches) padLift(p, v & 1); return;
		}
	}
	if (a >= 0x1FBC0000 && a < 0x1FBC0010) {
		atapiWrite(&s->drive, p->cycles, a >> 1 & 7, false, v);
		driveMoved(p);
		sys10DmaPump(p);
		return;
	}
	if (a >= 0x1FBA0012 && a < 0x1FBA001A) {
		s->ints &= (uint16_t) ~(1 << ((a - 0x1FBA0012) >> 1));
		return;
	}
	switch (a) {
	case 0x1FBA001A: s->ints &= v; return;
	case 0x1FBA0002: s->nameBit = 7, s->nameByte = 0; return;
	case 0x1FBA0008: i2cLines(s, v & 1, s->i2cData); return;
	case 0x1FBA000A: i2cLines(s, s->i2cClock, v & 1); return;
	}
	if ((a & ~3u) == 0x1FB60000) {
		s->fedAt = p->cycles;
		return;
	}
	if (s->log && (a & ~3u) != 0x1FB20000) fprintf(stderr, "sys10: write %08x = %04x (%04x) at %08x\n", a, v, mask, p->cpu.pc);
}

void sys10Audio(struct Psx* p, int16_t* samples, int n) {
	for (int i = 0; i < 2 * n; i++) samples[i] = (int16_t) (samples[i] * 3 / 4);
	atapiAudio(&p->sys10->drive, samples, n);
	if (p->sys10->mp3) ns10Mp3Audio(p->sys10->mp3, p->cycles, samples, n);
}
void sys10Input(struct Psx* p, int player, uint32_t held) {
	struct Sys10* const s = p->sys10;
	s->held[player & 3] = held;
	if (s->punches && !player) padPunch(p, held);
	if (s->motor && !player) motorPunch(p, held);
	enum { ROLL = 12 };  // (a frame, by the D-pad)
	if (s->rolls) sys10Roll(p, player, held & SYS573_LEFT ? -ROLL : held & SYS573_RIGHT ? ROLL : 0, held & SYS573_UP ? -ROLL : held & SYS573_DOWN ? ROLL : 0);
	if (s->io != NS10_MGEXIO) return;
	uint32_t const coins = ~namcoPort("MGEXIO_COIN", 0xFF, s->held, 0);
	for (int i = 0; i < 2; i++) {
		bool const in = coins >> 2 * i & 1;
		if (in && !s->coins[i] && !s->extra.coinAt[i]) s->extra.coinAt[i] = p->cycles;
		s->coins[i] = in;
	}
}
void sys10Analog(struct Psx* p, int n, uint16_t value) {
	if (n >= 1 && n <= 8) p->sys10->analog[n - 1] = value & 0x3FF;
}
bool sys10HasGuns(const struct Psx* p) {
	return p->sys10->cipher.table != NULL || p->sys10->scope;  // (the gun game's ROM board is the one with a table)
}
void sys10Gun(struct Psx* p, int player, float x, float y) {
	uint32_t* const aim = p->sys10->aim[player & 1];
	bool const beside = x < 0 || y < 0;
	if (p->sys10->scope && !player && !beside) ns10Mp3Aim(p->sys10->mp3, (uint16_t) (x * 0x3FF + 0.5f), (uint16_t) ((1 - y) * 0x3FF + 0.5f));
	aim[0] = beside ? 0 : (uint32_t) (x * 0x13F + 0.5f);
	aim[1] = beside ? 0 : (uint32_t) (y * 0xEF + 0.5f);
}

// --- starting it, and what's kept

// (how long the real one waits isn't known: the longest a game takes between two is 0.92 seconds)
bool sys10Expired(const struct Psx* p) {
	return p->sys10->fedAt && p->cycles - p->sys10->fedAt > WATCHDOG_TIME;
}
void sys10Reset(struct Psx* p) {
	struct Sys10* const s = p->sys10;
	if (s->motor) {
		pdrivePower(s->motor);
		s->motor->at = p->cycles;
	}
	atapiReset(&s->drive);
	memset(s->nand, 0, sizeof s->nand);
	flashReset(&s->flash);
	memset(&s->cipher.stream, 0, sizeof s->cipher.stream);
	s->ints = s->control = s->chip = 0;
	s->extra.control = s->extra.bus = 0;
	s->extra.runs = s->extra.alive = false;
	s->bank = 0;
	s->direct = s->driveIrq = s->i2cOn = s->i2cAnswers = false;
	s->i2cClock = s->i2cData = true;
	s->nameBit = 7, s->nameByte = 0, s->i2cBit = 0;
	if (s->mp3) ns10Mp3Reset(s->mp3, p->cycles);
	s->tickAt = p->cycles + TICK;
	psxSchedule(p, s->tickAt);
	p->sys10->fedAt = 0;
}

// The program is put in RAM that's in the BIOS's place: here it's there from the start
static uint8_t* program(const struct Sys10* s) {
	enum { SIZE = 0x400000, EARLY_SIZE = 0x62000 };
	static const struct { uint32_t page, pages, to; } parts[] = { { 0x40, 0xE0, 0 }, { 0x120, 0x1F00, 0x20000 } };
	uint8_t* const rom = malloc(SIZE);
	if (!rom) return NULL;
	memset(rom, 0x55, SIZE);
	for (uint32_t i = 0; s->flashData && i < EARLY_SIZE; i += 2) {
		uint16_t const v = ns10Order(&s->cipher, (uint16_t) ((s->flashData[i] | s->flashData[i + 1] << 8) ^ 0xAAAA));
		rom[i] = (uint8_t) v, rom[i + 1] = (uint8_t) (v >> 8);
	}
	for (int k = 0; k < 2 && !s->flashData; k++) for (uint32_t n = 0; n < parts[k].pages; n++) {
		const uint8_t* const from = s->chips[0] + (parts[k].page + n) * PAGE;
		uint8_t* const to = rom + parts[k].to + n * PAGE_DATA;
		for (int i = 0; i < PAGE_DATA; i += 2) {
			uint16_t const v = ns10Order(&s->cipher, (uint16_t) ((from[i] << 8 | from[i + 1]) ^ s->order));
			to[i] = (uint8_t) v, to[i + 1] = (uint8_t) (v >> 8);
		}
	}
	return rom;
}

bool sys10Start(struct Psx* p, char* problem, size_t size) {
	struct Sys10* const s = calloc(1, sizeof *s);
	if (!s) return false;
	const char* const machine = arcGame.set->machine;
	uint8_t* rom = NULL;
	if (!ns10Key(&s->cipher, machine, &s->count, &s->big, &s->io)) {
		snprintf(problem, size, "its ROM board isn't emulated yet");
		goto fail;
	}
	s->punches = !strncmp(machine, "ns10_ippo", 9);
	s->order = s->punches ? 0x5300 : 0xAAAA;
	uint32_t const chipSize = (s->big ? 65536u : 32768u) * PAGE;
	for (int i = 0; i < s->count; i++) {
		char tag[8];
		snprintf(tag, sizeof tag, "nand%d", i);
		const struct ArcMemory* const chip = arcMemory(tag);
		if (!chip || chip->size < chipSize) {
			snprintf(problem, size, "its memory %s isn't there", tag);
			goto fail;
		}
		s->chips[i] = chip->data;
		if (!i) s->settings = chip->data + NAND_SETTINGS, s->settingsSize = NAND_SETTINGS;
	}
	if (!s->count) {
		const struct ArcMemory *const flash = arcMemory("nand"), *const data = arcMemory("data");
		if (!flash || flash->size != FLASH_SIZE || !data) {
			snprintf(problem, size, "its program isn't there");
			goto fail;
		}
		s->flashData = flash->data, s->data = data->data, s->dataSize = data->size;
		s->settings = flash->data + FLASH_SETTINGS, s->settingsSize = FLASH_BLOCK;
		s->flash = (struct Flash) { .data = flash->data, .size = FLASH_SIZE, .maker = 0x89, .device = 0x15, .large = true };
	}
	const struct ArcMemory* const table = arcMemory("decrypter:nonlinear_table");
	if (table) s->cipher.table = table->data, s->cipher.tableSize = table->size;
	static const uint8_t names[] = { [NS10_NO_IO] = 0xFF, [NS10_EXIO] = 0x30, [NS10_MGEXIO] = 0x33, [NS10_EXFINAL] = 0x35 };
	s->extraName = names[s->io];
	if (table) s->extraName = 0x32;  // (the gun game's has no processor)
	s->sticks = !strncmp(machine, "ns10_gahaha", 11);
	s->mcuBus = (struct Tmp95Bus) { .ram = s->extra.ram, .low = s->extra.low, .analog = mcuAnalog };
	s->rolls = !strcmp(machine, "ns10_nflclsfb");
	if (s->rolls) s->mcuBus.send = ballsSent, s->mcuBus.receive = ballsAnswer;
	if (!strcmp(machine, "ns10_kd2001")) {
		const struct ArcMemory* const motorRom = arcMemory("pdrivecpu");
		if (!motorRom || motorRom->size != 0x20000) {
			snprintf(problem, size, "its motor board's program isn't there");
			goto fail;
		}
		s->motor = calloc(1, sizeof *s->motor);
		if (!s->motor) goto fail;
		s->motor->rom = motorRom->data, s->motor->romSize = motorRom->size;
		s->motor->log = getenv("PSX_ARCLOG") != NULL;
		s->mcuBus.send = driveSent, s->mcuBus.receive = driveAnswer, s->mcuBus.second = true;
	}
	s->h8Bus = (struct H8Bus) { .rom = s->extra.ram, .romMask = EXTRA_RAM - 1, .written = true, .read = h8Read, .write = h8Write, .in = h8In, .out = h8Out };
	const struct ArcMemory* const kept = arcMemory("exio:nvram");
	if (kept) memcpy(s->extra.ram, kept->data, kept->size < EXTRA_RAM ? kept->size : EXTRA_RAM);
	owner = p;
	rom = program(s);
	if (!rom) goto fail;
	struct Disc* disc = NULL;
	if (arcGame.discCount && !(disc = discOpen(arcGame.discs[0]))) {
		snprintf(problem, size, "its disc image can't be read");
		goto fail;
	}
	atapiInit(&s->drive, disc);
	s->log = s->drive.log = getenv("PSX_ARCLOG") != NULL;
	s->scope = !strcmp(machine, "ns10_g13jnr");
	if ((s->scope || !strcmp(machine, "ns10_nicetsuk") || !strcmp(machine, "ns10_squizchs")) && !(s->mp3 = ns10Mp3Create(s->log))) goto fail;
	for (int i = 0; i < 8; i++) s->analog[i] = 0x200;
	for (int i = 0; i < 2; i++) s->aim[i][0] = 0xA0, s->aim[i][1] = 0x78;
	p->sys10 = s;
	p->board = p->boardHigh = true;
	p->boardTop = s->io != NS10_NO_IO;  // (the input board has what's above the program)
	spuSetBoard(p);
	psxBoardRom(p, rom, 0x400000);
	free(rom);
	psxRamMegabytes(p, 4);
	p->gpu.rowMask = 1023;
	p->softScale = 1;
	p->boardClock = p->cpuClock = 150;  // (100 MHz over the console's 67.7)
	sys10Reset(p);
	return true;
fail:
	free(rom);
	if (s) free(s->motor);
	free(s);
	return false;
}
void sys10Stop(struct Psx* p) {
	if (!p->sys10) return;
	spuSetBoard(NULL);
	if (p->sys10->drive.disc) discClose(p->sys10->drive.disc);
	ns10Mp3Free(p->sys10->mp3);
	free(p->sys10->motor);
	free(p->sys10);
	p->sys10 = NULL;
	p->board = p->boardHigh = p->boardTop = false;
}

void sys10State(struct Psx* p, struct SaveState* s) {
	struct Sys10* const b = p->sys10;
	atapiState(&b->drive, s, p->cycles);
	STATE(s, b->nand);
	STATE(s, b->flash.mode);
	STATE(s, b->flash.readyAt);
	STATE(s, b->cipher.stream);
	STATE(s, b->table);
	STATE(s, b->programs);
	STATE(s, b->extra);
	if (b->mp3) ns10Mp3State(b->mp3, s, p->cycles);
	STATE(s, b->fedAt);
	STATE(s, b->coins);
	STATE(s, b->tickAt);
	STATE(s, b->ints);
	STATE(s, b->control);
	STATE(s, b->chip);
	STATE(s, b->order);
	STATE(s, b->bank);
	STATE(s, b->direct);
	STATE(s, b->driveIrq);
	STATE(s, b->nameBit);
	STATE(s, b->nameByte);
	STATE(s, b->pad);
	STATE(s, b->balls);
	if (s->load && s->data) {
		STATE_BOOLS(&b->pad.lifts);
		b->balls.gotten %= BALL_PACKET;
		if (b->balls.left > BALL_PACKET) b->balls.left = 0;
		b->pad.at = b->pad.at < 0 ? 0 : b->pad.at > PAD_TOP ? PAD_TOP : b->pad.at;
		b->pad.movedAt = stateClamp(b->pad.movedAt, 0, p->cycles);
	}
	if (b->motor) {
		pdriveState(b->motor, s);
		STATE(s, b->motorHeld);
		if (s->load && s->data) b->motor->at = stateClamp(b->motor->at, 0, p->cycles);
	}
	STATE(s, b->i2cBit);
	STATE(s, b->i2cClock);
	STATE(s, b->i2cData);
	STATE(s, b->i2cOn);
	STATE(s, b->i2cAnswers);
	STATE(s, b->aim);
	STATE(s, b->analog);
	stateBytes(s, b->settings, b->settingsSize);
	if (!s->load || !s->data) return;
	STATE_BOOLS(&b->cipher.stream.active, &b->direct, &b->driveIrq, &b->i2cClock, &b->i2cData, &b->i2cOn, &b->i2cAnswers);
	for (int i = 0; i < CHIPS; i++) {
		struct Nand* const n = &b->nand[i];
		n->page &= 0xFFFF;
		if (n->byte > PAGE) n->byte = PAGE;
		if (n->mode > NAND_NAMES) n->mode = NAND_IDLE;
		if (n->given > 3) n->given = 3;
		if (n->part > 2) n->part = 0;
	}
	flashLoaded(&b->flash, p->cycles);
	b->tickAt = stateClamp(b->tickAt, p->cycles - SECOND, p->cycles + TICK);
	b->bank &= 31;
	b->fedAt = stateClamp(b->fedAt, 0, p->cycles);
	struct Extra* const e = &b->extra;
	STATE_BOOLS(&e->runs, &e->alive, &b->coins[0], &b->coins[1]);
	for (int i = 0; i < 3; i++) {
		STATE_BOOLS(&e->hoppers[i].motor, &e->hoppers[i].line);
		if (e->hoppers[i].next) e->hoppers[i].next = stateClamp(e->hoppers[i].next, p->cycles - SECOND, p->cycles + HOPPER_PART);
	}
	e->at = stateClamp(e->at, 0, p->cycles + SECOND / 25);
	for (int i = 0; i < 2; i++) e->coinAt[i] = stateClamp(e->coinAt[i], 0, p->cycles);
	for (int i = 0; i < 8; i++) b->analog[i] &= 0x3FF;
	int64_t const most = p->cycles - e->at > 0 ? p->cycles - e->at : 0;
	if (e->runs && b->io == NS10_EXIO) e->mcu.clock = stateClamp(e->mcu.clock, most * 32 / 49 - SECOND, most * 32 / 49 + 4096);
	tmp95Loaded(&e->mcu, &b->mcuBus);
	if (b->io == NS10_MGEXIO && e->alive) h8Loaded(&e->h8, H8_3007_SMALL);
	b->nameBit &= 7;
	if (b->nameByte > 32) b->nameByte = 32;
	if (b->i2cBit > 8) b->i2cBit = 0;
	touched(p);
}

int64_t sys10SettingsDirty(const struct Psx* p) {
	return p->sys10->dirty ? p->cycles - p->sys10->dirtyAt + 1 : 0;
}
// (a medal game's file has the input board's memory after the chip's part)
static uint8_t* keptWhole(const struct Sys10* s, size_t* size) {
	*size = s->settingsSize + EXTRA_RAM;
	uint8_t* const whole = malloc(*size);
	if (whole) memcpy(whole, s->settings, s->settingsSize), memcpy(whole + s->settingsSize, s->extra.ram, EXTRA_RAM);
	return whole;
}
bool sys10SaveSettings(struct Psx* p, const char* path) {
	struct Sys10* const s = p->sys10;
	bool saved;
	if (s->io == NS10_MGEXIO) {
		size_t size;
		uint8_t* const whole = keptWhole(s, &size);
		saved = whole && arcKeep(path, "NS10SET", whole, size);
		free(whole);
	} else {
		saved = arcKeep(path, "NS10SET", s->settings, s->settingsSize);
	}
	if (saved) s->dirty = false;
	return saved;
}
bool sys10LoadSettings(struct Psx* p, const char* path) {
	struct Sys10* const s = p->sys10;
	bool found;
	if (s->io == NS10_MGEXIO) {
		size_t size;
		uint8_t* const whole = keptWhole(s, &size);
		found = whole && arcBring(path, "NS10SET", whole, size);
		if (found) memcpy(s->settings, whole, s->settingsSize), memcpy(s->extra.ram, whole + s->settingsSize, EXTRA_RAM);
		free(whole);
	} else {
		found = arcBring(path, "NS10SET", s->settings, s->settingsSize);
	}
	if (found) s->dirty = false;
	return found;
}

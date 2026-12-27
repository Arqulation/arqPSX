/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/sys573.h"

#include "arcade/atapi.h"
#include "arcade/cartridge.h"
#include "arcade/digital.h"
#include "arcade/motion.h"
#include "arcade/msu.h"
#include "arcade/files.h"
#include "arcade/reader.h"
#include "arcade/sets.h"
#include "inplace.h"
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

// National's ADC0834 (4 channels), and its larger ADC0838 (8, with a select bit more), read a bit at a time. After CS falls: a start bit, single-ended or
// differential, odd or even, select, then a clock to settle and the 8 bits from the highest.
struct Adc {
	uint8_t in[8];
	bool wide;
	bool cs, clock, di, out;
	uint8_t bits, setup, value;
};

// Its SARS line: high from the channel's last bit until the value's 8 bits are out
static bool adcBusy(const struct Adc* c) {
	int const first = 4 + c->wide;
	return !c->cs && c->bits >= first && c->bits < first + 9;
}

static void adcWrite(struct Adc* c, bool cs, bool clock, bool di) {
	int const first = 4 + c->wide;
	if (cs) {
		c->bits = c->setup = 0;
		c->out = true;
	} else if (clock && !c->clock) {
		// (it takes its input as the clock rises)
		if (c->bits == 0) {
			if (di) c->bits = 1;
		} else if (c->bits < first) {
			c->setup = (uint8_t) (c->setup << 1 | di);
			if (++c->bits == first) {
				bool const single = c->setup >> (2 + c->wide) & 1, odd = c->setup >> (1 + c->wide) & 1;
				int const pair = (c->setup & (c->wide ? 3 : 1)) * 2;
				if (single) {
					c->value = c->in[pair + odd];
				} else {
					int const d = c->in[pair + odd] - c->in[pair + !odd];
					c->value = d < 0 ? 0 : (uint8_t) d;
				}
			}
		}
	} else if (!clock && c->clock && c->bits >= first) {
		// (and gives its output as it falls: a leading 0, then the value)
		int const n = c->bits - first;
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

// A control's switch: the bits of a port it turns over while it's held, by its player and bit of enum
enum { PORT_IN1, PORT_IN2, PORT_IN3, PORT_REEL, PORT_PADS, PORT_KICK1, PORT_KICK2, PORT_KICK3, PORT_GUNSAFE, PORTS };
struct Wire {
	uint8_t port, player;
	uint32_t held, mask;
};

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
	uint32_t held[4];
	uint16_t reelAt, reelZero;  // the fishing rod's reel: a 12-bit count, and where it was last zeroed
	bool hasReel;
	bool solo;              // the dance cabinet for one: player 2's Start is wired low, by which its games know it
	struct Reader* reader;  // the players' memory cards' (NULL: none)
	int8_t discAt;          // in arcGame.discs, -1 for none
	bool discChosen;        // the player has changed it, so it's no longer done for them
	bool hasKaraoke;        // the karaoke cabinet's board: its number, a serial port to a PC with nobody on it, a coin box
	uint8_t uart[2][8];     // that port's two halves' registers, as written
	uint16_t coinBox;
	bool hasKick, hasGun;   // the kicking game's three rows of beams; the gun game's gun and its motors
	struct Ds2401 boardId;  // the number of the board either is on
	uint8_t shutter;        // the gun game's tank shutter: 0 shut to 100 open
	bool cableOut;
	bool hasPads;           // the boxing game's 6 punch pads, on a converter in the cartridge
	struct Adc padAdc;
	int32_t padOut[6];      // how far motors have pushed each out, in cycles of PAD_TIME
	int8_t padMotor[6];     // 1 out, -1 in
	int64_t padsAt;
	struct Wire wires[96];  // what the cabinet's controls are wired to
	int wireCount;
	uint32_t knobMask[2];  // the guitars' effect knobs: 2 bits each of IN2, 0 when there's none
	uint8_t knob[2];
	int64_t flashAt, settingsAt;  // when each was last written
	bool hasStage;
	struct Stage stage[2];
	struct Atapi drive;
	bool driveIrq;
	bool fromDisc, ownInstalls;      // how it starts (fitCartridge)
	struct Cartridge cartridges[2];  // the game's, and the one it's installed with, if it has one
	struct Cartridge* cartridge;     // the one in the slot
	uint8_t installLock[512 + 40];   // what the second one holds when it's new
	bool flashDirty, settingsDirty;
	int64_t clockOff;        // how far the game has set the clock from the real time
	struct Digital* digital;  // its sound board, when the game has one
	struct Msu* unit;         // the box that links cabinets, on its serial port, when the game comes with that's disc
	struct Motion* motion;    // or the fighting cabinet's sensors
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
			int64_t const was = s->clockBase + (p->cycles - s->clockAt) / CPU_HZ;
			s->clockBase = (int64_t) timegm(&t);
			s->clockOff += s->clockBase - was;
			s->settingsDirty = true;
			s->settingsAt = p->cycles;
			s->clockAt = p->cycles;
		}
		return;
	}
	s->nvram[a] = v;
}

// --- the bus

static uint32_t pressed(const struct Sys573* s, int port) {
	uint32_t v = 0;
	for (int i = 0; i < s->wireCount; i++) {
		const struct Wire* w = &s->wires[i];
		if (w->port == port && (s->held[w->player] & w->held)) v |= w->mask;
	}
	return v;
}

// The set's list of what its cabinet's controls are wired to, as wires
static void wire(struct Sys573* s) {
	static const char* const ports[PORTS] = { "IN1", "IN2", "IN3", "uPD4701_switches", "PADS", "KICK_SENSOR1", "KICK_SENSOR2", "KICK_SENSOR3", "SENSOR" };
	static const uint32_t buttons[10] = { SYS573_BUTTON1, SYS573_BUTTON2, SYS573_BUTTON3, SYS573_BUTTON4, SYS573_BUTTON5, SYS573_BUTTON6,
	                                      SYS573_BUTTON7, SYS573_BUTTON8, SYS573_BUTTON9, SYS573_BUTTON10 };
	const struct ArcInputList* list = &arcInputs[arcGame.set->inputs];
	for (int i = list->first; i < list->first + list->count; i++) {
		int port = 0;
		while (port < PORTS && strcmp(arcStrings[arcPorts[i].tag], ports[port])) port++;
		// (a dance stage's arrows come in where the lever would)
		if (!strcmp(arcStrings[arcPorts[i].tag], "STAGE")) port = PORT_IN2;
		if (port == PORT_REEL) s->hasReel = true;
		if (port == PORT_PADS) s->hasPads = s->padAdc.wide = true;
		if (port == PORTS) continue;
		for (int k = arcPorts[i].first; k < arcPorts[i].first + arcPorts[i].count; k++) {
			const struct ArcField* f = &arcFields[k];
			uint32_t held = 0;
			if (f->kind == ARC_FIELD_DIAL && port == PORT_IN2 && f->player < 2) s->knobMask[f->player] = f->mask;
			switch (f->kind) {
			case ARC_FIELD_UP: held = SYS573_UP; break;
			case ARC_FIELD_DOWN: held = SYS573_DOWN; break;
			case ARC_FIELD_LEFT: held = SYS573_LEFT; break;
			case ARC_FIELD_RIGHT: held = SYS573_RIGHT; break;
			case ARC_FIELD_UP2: held = SYS573_UP2; break;
			case ARC_FIELD_DOWN2: held = SYS573_DOWN2; break;
			case ARC_FIELD_LEFT2: held = SYS573_LEFT2; break;
			case ARC_FIELD_RIGHT2: held = SYS573_RIGHT2; break;
			case ARC_FIELD_BUTTON:
				if (port == PORT_PADS && f->number >= 1 && f->number <= 6) held = buttons[sys573Columns[f->number - 1] - 1];
				else if (f->number >= 1 && f->number <= 10) held = buttons[f->number - 1];
				break;
			case ARC_FIELD_START: held = SYS573_START; break;
			case ARC_FIELD_COIN: held = SYS573_COIN; break;
			case ARC_FIELD_SERVICE: held = SYS573_SERVICE; break;
			case ARC_FIELD_TEST: held = SYS573_TEST; break;
			}
			if (!held || f->player > 3 || s->wireCount == (int) (sizeof s->wires / sizeof *s->wires)) continue;
			s->wires[s->wireCount++] = (struct Wire) { (uint8_t) port, f->player, held, f->mask };
		}
	}
}

// The pads: a punch puts one all the way in. (Half a second out, 50 to 150 of 255, by MAME's notes)
enum { PAD_TIME = CPU_HZ / 2 };
static void padsMove(struct Psx* p, struct Sys573* s) {
	uint32_t const punched = pressed(s, PORT_PADS);
	int64_t const time = p->cycles - s->padsAt > PAD_TIME ? PAD_TIME : p->cycles - s->padsAt;
	s->padsAt = p->cycles;
	for (int i = 0; i < 6; i++) {
		int64_t const at = punched >> i & 1 ? 0 : s->padOut[i] + time * s->padMotor[i];
		s->padOut[i] = (int32_t) (at < 0 ? 0 : at > PAD_TIME ? PAD_TIME : at);
		s->padAdc.in[i] = (uint8_t) (205 - (int64_t) s->padOut[i] * 100 / PAD_TIME);
	}
}

static uint32_t in1(struct Psx* p, struct Sys573* s) {
	// (DIP 4 is on, it starts from flash, but for the installation cartridge, which goes with it off. The bits not
	// wired to anything known read 0, as in MAME's notes; so do the JVS port's, 19 to 21, with nothing there: 19 is whether
	// what's on it has no address yet, 20 whether a reply waits. Empty PC card slots, 26 and 27, read 1)
	uint32_t v = 0x1F001007;
	if (s->fromDisc) v |= 8;
	for (int i = 0; i < 2; i++) if (s->card[i]) v &= ~(0x04000000u << i);
	if (s->h8) v |= (uint32_t) (s->h8[s->h8At] & 15) << 4;
	if (s->adc.out) v |= 0x10000;
	if (adcBusy(&s->adc)) v |= 0x20000;
	if (cartridgeData(s->cartridge)) v |= 0x40000;
	if (cartridgeId(s->cartridge, p->cycles)) v |= 0x4000;
	if (s->hasPads) v |= (s->padAdc.out ? 0x100u : 0) | (adcBusy(&s->padAdc) ? 0x200u : 0);
	if (s->reader) v |= (readerAddressed(s->reader) ? 0 : 0x80000u) | (readerReady(s->reader) ? 0x100000u : 0);
	return v ^ pressed(s, PORT_IN1);
}

static uint32_t in2(struct Sys573* s) {
	uint32_t v = ~pressed(s, PORT_IN2);
	if (s->solo) v &= ~0x80u;
	if (s->hasGun && s->shutter) v &= ~0x100u;
	for (int i = 0; i < 2; i++) if (s->knobMask[i]) v = (v & ~s->knobMask[i]) | (s->knobMask[i] & (s->knob[i] * 0x101u));
	if (s->hasStage) v &= 0xFFFF0000 | stageLines(&s->stage[0]) << 8 | stageLines(&s->stage[1]);
	return v;
}

static uint32_t in3(struct Sys573* s) {
	uint32_t const v = ~pressed(s, PORT_IN3);
	return s->hasGun && !s->cableOut ? v & ~0x02000000u : v;
}

// The drive's interrupt is the CPU's 10, and it's next to be run when it's done with what it's at
static void driveMoved(struct Psx* p, struct Sys573* s) {
	bool const irq = s->drive.irq && !(s->drive.control & 2);
	if (irq && !s->driveIrq) psxIrq(p, IRQ_LIGHTPEN);
	s->driveIrq = irq;
	if (s->drive.due) psxSchedule(p, s->drive.due);
}

static void cartridgeLines(struct Psx* p, struct Sys573* s) {
	if (s->hasPads) {
		padsMove(p, s);
		adcWrite(&s->padAdc, s->security & 1, s->security & 2, s->security & 0x20);
	}
	cartridgeWrite(s->cartridge, p->cycles, (uint8_t) s->security, !(s->control & 0x40));
}

void sys573Run(struct Psx* p) {
	struct Sys573* s = p->sys573;
	atapiRun(&s->drive, p->cycles);
	driveMoved(p, s);
	sys573DmaPump(p);
	if (s->unit) msuRun(p, s->unit);
	if (s->motion) motionRun(p, s->motion);
}

bool sys573HasLine(const struct Psx* p) {
	return p->sys573->unit || p->sys573->motion;
}

// The front's sensors are the buttons as they lie on a pad, the top ones its shoulders; each side's two columns are
// a direction
static void watch(struct Sys573* s) {
	static const uint32_t zones[8] = { SYS573_BUTTON5, SYS573_BUTTON6, SYS573_BUTTON3, SYS573_BUTTON4, SYS573_BUTTON1, SYS573_BUTTON2, SYS573_LEFT, SYS573_RIGHT };
	uint32_t broken = 0;
	for (int i = 0; i < 8; i++) if (s->held[0] & zones[i]) broken |= i < 6 ? 1u << i : 3u << (i * 2 - 6);
	motionZones(s->motion, broken);
}

uint16_t sys573LineRead(struct Psx* p, unsigned reg) {
	if (p->sys573->unit) return msuLineRead(p, p->sys573->unit, reg);
	watch(p->sys573);
	return motionLineRead(p, p->sys573->motion, reg);
}

void sys573LineWrite(struct Psx* p, unsigned reg, uint16_t v) {
	if (p->sys573->unit) msuLineWrite(p, p->sys573->unit, reg, v);
	else motionLineWrite(p, p->sys573->motion, reg, v);
}

bool sys573Cartridge(const struct Psx* p) {
	return p->sys573->cartridge->lock != LOCK_NONE;
}

void sys573Audio(struct Psx* p, int16_t* samples, int n) {
	atapiAudio(&p->sys573->drive, samples, n);
	if (p->sys573->digital) digitalAudio(p->sys573->digital, p->cycles, samples, n);
	if (p->sys573->unit) msuAudio(p->sys573->unit, p->cycles, samples, n);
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

// Half of a PC16552 with nothing on its line: always ready to send, never anything received
static uint8_t uartRead(const uint8_t* r, int n) {
	bool const divisor = r[3] & 0x80;
	switch (n) {
	case 0: case 1: return divisor ? 0 : n ? r[1] & 0x0F : 0;
	case 2: return (r[1] & 2 ? 2 : 1) | (r[2] & 1 ? 0xC0 : 0);
	case 5: return 0x60;
	case 6: return r[4] & 0x10 ? (uint8_t) ((r[4] & 3) << 4 | (r[4] & 12) << 4) : 0;
	default: return r[n];
	}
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
	case 0x1F400008: return !high ? (uint16_t) in2(s) : s->reader ? readerRead(s->reader) : 0;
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
	if (s->hasKick && a >= 0x1F640000 && a < 0x1F640100) {
		switch (a & 0xFE) {
			case 0x80: return (uint16_t) ((~pressed(s, PORT_KICK1) & ~0x100u) | (ds2401Read(&s->boardId, p->cycles) ? 0x100 : 0));
			case 0x90: return (uint16_t) ~pressed(s, PORT_KICK2);
			case 0xA0: return (uint16_t) ~pressed(s, PORT_KICK3);
		}
		return 0;
	}
	if (s->hasGun && a >= 0x1F640000 && a < 0x1F640100) {
		switch (a & 0xFE) {  // (how the gun's aim is read isn't known: it's held at the middle)
			case 0x80: return 0x2F | (ds2401Read(&s->boardId, p->cycles) ? 0x80 : 0);
			case 0x88: return pressed(s, PORT_GUNSAFE) ? 0 : 0x80;
		}
		return 0;
	}
	if (s->hasKaraoke && a >= 0x1F640000 && a < 0x1F640100) {
		if ((a & 0xE0) == 0x80 && (a & 0x10)) return uartRead(s->uart[0], a >> 1 & 7);
		if ((a & 0xF0) == 0xA0) return uartRead(s->uart[1], a >> 1 & 7);
		switch (a & 0xFE) {
			case 0xE0: return ds2401Read(&s->boardId, p->cycles);
			case 0xF8: return s->coinBox;
		}
		return 0;
	}
	if (s->hasReel && (a == 0x1F640098 || a == 0x1F64009A)) {
		uint16_t const n = (uint16_t) ((s->reelAt - s->reelZero) & 0xFFF);
		return a & 2 ? (uint16_t) (n >> 8 | (pressed(s, PORT_REEL) ? 0x20 : 0)) : n & 0xFF;
	}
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
			s->flashDirty = true;
			s->flashAt = p->cycles;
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
		if ((mask & 0xFF) && (uint8_t) v != s->nvram[(a & 0x3FFF) >> 1] && ((a & 0x3FFF) >> 1) < NVRAM_SIZE - 8) {
			s->settingsDirty = true;
			s->settingsAt = p->cycles;
			s->settingsAt = p->cycles;
		}
		if (mask & 0xFF) nvramWrite(p, s, (a & 0x3FFF) >> 1, (uint8_t) v);
	} else if (s->hasPads && (a == 0x1F640090 || a == 0x1F640098)) {
		static const struct { uint8_t pad, out, in; } motors[2][4] = { { { 0, 7, 0 }, { 1, 6, 1 }, { 2, 5, 2 }, { 3, 3, 4 } }, { { 4, 0, 3 }, { 5, 1, 2 } } };
		padsMove(p, s);
		int const half = a >> 3 & 1;
		for (int i = 0; i < (half ? 2 : 4); i++) s->padMotor[motors[half][i].pad] = (int8_t) ((v >> motors[half][i].out & 1) - (v >> motors[half][i].in & 1));
	} else if (s->hasKaraoke && a >= 0x1F640000 && a < 0x1F640100) {
		int const o = (int) (a & 0xFE);  // (its other places are lamps and the choice of picture)
		if (o >= 0x90 && o < 0xB0) {
			uint8_t* u = s->uart[o >= 0xA0];
			int const n = o >> 1 & 7;
			if (n > 1 || !(u[3] & 0x80)) u[n] = (uint8_t) v;
		} else if (o == 0xE0) ds2401Write(&s->boardId, p->cycles, v & 1);
		else if (o == 0xF8) s->coinBox = v;
	} else if (s->hasKick && a == 0x1F6400C0) {
		ds2401Write(&s->boardId, p->cycles, !(v & 0x8000));
	} else if (s->hasGun && a == 0x1F640098) {
		ds2401Write(&s->boardId, p->cycles, v & 0x20);
	} else if (s->hasGun && a == 0x1F6400A8) {
		if ((v & 0xA0) == 0x20) s->cableOut = true;
		if ((v & 0xA0) == 0x80) s->cableOut = false;
		if ((v & 0x0A) == 0x02 && s->shutter > 0) s->shutter--;
		if ((v & 0x0A) == 0x08 && s->shutter < 100) s->shutter++;
	} else if (s->hasReel && a == 0x1F6400A0) {
		s->reelZero = s->reelAt;
	} else if (s->digital && a >= 0x1F640000 && a < 0x1F640100) {
		digitalWrite(s->digital, p->cycles, a & 0xFE, v);
		if (s->hasStage && ((a & 0xFE) == 0xE0 || (a & 0xFE) == 0xE4)) stageWrite(&s->stage[a >> 2 & 1], v & 0x1000, v & 0x2000);
	} else if (s->hasStage && (a == 0x1F640080 || a == 0x1F640088)) {  // (its other bits and 90, 98 are lamps)
		stageWrite(&s->stage[a >> 3 & 1], v & 0x20, v & 4);
	} else if (s->reader && a == 0x1F680000) {
		readerWrite(s->reader, v);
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
	p->sys573->held[player & 3] = held;
}

void sys573Reel(struct Psx* p, int moved) {
	p->sys573->reelAt = (uint16_t) ((p->sys573->reelAt + moved) & 0xFFF);
}
void sys573Knob(struct Psx* p, int player, int at) {
	p->sys573->knob[player & 1] = (uint8_t) (at & 3);
}
void sys573Analog(struct Psx* p, int channel, uint8_t value) {
	p->sys573->adc.in[channel & 3] = value;
}

// The cartridge for what's next: the installation's, when there is one, until the game is in the flash
// (and its disc, when it installs from one and runs with another)
static bool putDisc(struct Sys573* s, int n) {
	struct Disc* d = n < 0 ? NULL : discOpen(arcGame.discs[n]);
	if (n >= 0 && !d) return false;
	struct Disc* old = s->drive.disc;
	atapiDisc(&s->drive, d);
	if (old) discClose(old);
	s->discAt = (int8_t) n;
	return true;
}

static uint8_t* lockPart(struct Cartridge* c, int part, size_t* n) {
	struct X76* x = &c->x76;
	struct Zs01* z = &c->zs01;
	static const uint8_t sizes[6] = { 4, 8, 8, 8, 8, 0 };
	uint8_t* const x76[6] = { x->answer, x->passWrite, x->passRead, x->passConfig, x->config, x->data };
	uint8_t* const zs01[6] = { z->answer, z->keyCommand, z->keyData, NULL, z->config, z->data };
	if (c->lock == LOCK_NONE) return NULL;
	*n = part < 5 ? sizes[part] : c->lock == LOCK_X76 ? sizeof x->data : sizeof z->data;
	return c->lock == LOCK_X76 ? x76[part] : zs01[part];
}

static void lockCopy(struct Cartridge* c, uint8_t* to) {
	memset(to, 0, 512 + 40);
	size_t at = 0, n;
	for (int part = 0; part < 6; part++) {
		const uint8_t* b = lockPart(c, part, &n);
		if (b) memcpy(to + at, b, n), at += n;
	}
}

// While there's nothing in flash the game starts from its disc, to put itself there, with the cartridge for that
// in the slot. The dance conversions install with their own, then want the converted game's until they've marked it
static void fitCartridge(struct Sys573* s) {
	bool blank = true;
	for (int i = 0; i < 0x1000 && blank; i++) blank = s->flash[0].data[i] == 0xFF && s->flash[1].data[i] == 0xFF;
	s->fromDisc = blank && s->cartridges[1].lock != LOCK_NONE;
	uint8_t now[sizeof s->installLock];
	lockCopy(&s->cartridges[1], now);
	bool const marked = memcmp(now, s->installLock, sizeof now);
	s->cartridge = &s->cartridges[s->ownInstalls ? !blank && !marked && s->cartridges[1].lock != LOCK_NONE : s->fromDisc];
	int const disc = blank ? 0 : arcGame.discCount - 1;
	if (arcGame.discCount > 1 && !s->discChosen && disc != s->discAt && putDisc(s, disc)) s->drive.swapped = false;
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
	ds2401Reset(&s->boardId);
	if (s->digital) digitalReset(s->digital, p->cycles);
	if (s->unit) msuReset(p, s->unit);
	if (s->motion) motionReset(s->motion);
	if (s->reader) readerReset(s->reader);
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
	bool reader;
} machines[] = {
	{ "ddr3m", 1, 1, { 0, 32 }, 1 }, { "ddr3mp", 1, 1, { 0, 32 }, 1 }, { "ddrusa", 1, 1, { 0, 0 }, 0 },
	{ "ddr5m", 1, 1, { 0, 32 }, 1 }, { "dsfdct", 1, 1, { 0, 32 }, 0 }, { "dsfdr", 1, 1, { 0, 0 }, 0 },
	{ "dsem", 1, 1, { 0, 0 }, 0 }, { "dsem2", 1, 1, { 0, 32 }, 0 }, { "ddrsolo", 1, 0, { 0, 0 }, 0 },
	{ "ddrsbm", 1, 0, { 0, 0 }, 0 }, { "ddrs2k", 1, 0, { 0, 0 }, 0 }, { "ddr4ms", 1, 0, { 0, 32 }, 1 },
	{ "drmn2m", 1, 0, { 0, 0 }, 0 }, { "drmn4m", 1, 0, { 0, 0 }, 0 }, { "drmn9m", 1, 0, { 0, 0 }, 0 },
	{ "drmn10m", 1, 0, { 0, 0 }, 0 }, { "gtrfrk3m", 1, 0, { 16, 0 }, 1 }, { "gtrfrk5m", 1, 0, { 32, 0 }, 0 },
	{ "gtrfrk7m", 1, 0, { 32, 0 }, 0 }, { "gtfrk10m", 1, 0, { 32, 0 }, 0 }, { "gtfrk11m", 1, 0, { 32, 0 }, 0 },
	{ "dmx", 1, 0, { 0, 0 }, 0 }, { "mamboagg", 1, 0, { 0, 0 }, 0 }, { "mamboagga", 1, 0, { 0, 0 }, 0 },
	{ "gchgchmp", 0, 0, { 16, 0 }, 0 }, { "ddr2ml", 0, 0, { 16, 0 }, 1 }, { "ddrbocd", 0, 0, { 16, 0 }, 0 },
	{ "gtrfrk2m", 0, 0, { 32, 0 }, 0 }, { "gtrfrk2ml", 0, 0, { 32, 0 }, 1 }, { "pnchmn", 0, 0, { 32, 0 }, 0 },
	{ "animechmp", 0, 0, { 32, 0 }, 0 }, { "gbbchmp", 0, 0, { 32, 0 }, 0 }, { "pnchmn2", 0, 0, { 32, 64 }, 0 },
	{ "ddr2mc2", 0, 0, { 0, 0 }, 1 },
	{ "dsfdcta", 0, 0, { 0, 32 }, 0 }, { "gunmania", 0, 0, { 0, 32 }, 0 },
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
	p->board = true;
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
	lockCopy(&s->cartridges[1], s->installLock);
	struct Disc* disc = NULL;
	if (arcGame.discCount && !(disc = discOpen(arcGame.discs[0]))) {
		sys573Stop(p);
		snprintf(problem, size, "its disc image can't be read");
		return false;
	}
	atapiInit(&s->drive, disc);
	s->discAt = disc ? 0 : -1;
	s->ownInstalls = !strncmp(arcGame.set->name, "dsfdct", 6);
	fitCartridge(s);
	spuSetBoard(p);
	s->clockBase = 978307200;  // 2001: the frontend sets the real time
	s->clockAt = p->cycles;
	s->adc.out = s->adc.cs = true;
	for (int i = 0; i < 4; i++) s->adc.in[i] = 0x80;
	wire(s);
	s->hasStage = !strcmp(arcGame.set->init, "ddr");
	s->solo = !strcmp(arcGame.set->machine, "ddrs2k") || !strcmp(arcGame.set->machine, "ddr4ms") || !strcmp(arcGame.set->machine, "ddrsbm");
	s->hasKaraoke = !strcmp(arcGame.set->machine, "ddrk");
	if (s->hasKaraoke) {
		uint8_t* number = arcChipFile("k573kara", 0x2B977F4D, 8);
		if (number) memcpy(s->boardId.id, number, 8);
		free(number);
	}
	s->hasKick = !strcmp(arcGame.set->machine, "kicknkick");
	s->hasGun = !strcmp(arcGame.set->machine, "gunmania");
	const struct ArcMemory* boardId = arcMemory("ds2401_id");
	if (boardId && boardId->size == sizeof s->boardId.id) memcpy(s->boardId.id, boardId->data, sizeof s->boardId.id);
	ds2401Reset(&s->boardId);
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
		if (machines[i].reader) made = made && (s->reader = readerCreate(p->sio.card));
		if (!made) {
			sys573Stop(p);
			snprintf(problem, size, "not enough memory");
			return false;
		}
	}
	if (*arcGame.unitDisc) s->unit = msuCreate(arcGame.unitDisc, arcGame.unitStandIn);
	if (!strncmp(arcGame.set->name, "mrtlbeat", 8)) s->motion = motionCreate();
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
	msuFree(p->sys573->unit);
	motionFree(p->sys573->motion);
	readerFree(p->sys573->reader);
	if (p->sys573->drive.disc) discClose(p->sys573->drive.disc);
	free(p->sys573);
	p->sys573 = NULL;
	p->board = false;
}

bool sys573Cards(const struct Psx* p) {
	return p->sys573->reader;
}

bool sys573Disc(struct Psx* p, int n) {
	if (n >= arcGame.discCount) return false;
	p->sys573->discChosen = true;
	return putDisc(p->sys573, n);
}
int sys573DiscAt(const struct Psx* p) {
	return p->sys573->discAt;
}

void sys573Clock(struct Psx* p, int64_t now) {
	struct Sys573* s = p->sys573;
	s->clockBase = now + s->clockOff;
	s->clockAt = p->cycles;
}

void sys573State(struct Psx* p, struct SaveState* s) {
	struct Sys573* b = p->sys573;
	STATE(s, b->adc);
	STATE(s, b->control);
	STATE(s, b->security);
	STATE(s, b->nvram);
	STATE(s, b->clockBase);
	STATE(s, b->clockAt);
	STATE(s, b->clockOff);
	STATE(s, b->h8At);
	STATE(s, b->h8Clock);
	STATE(s, b->stage);
	STATE(s, b->reelAt);
	STATE(s, b->reelZero);
	STATE(s, b->padAdc);
	STATE(s, b->padOut);
	STATE(s, b->padMotor);
	STATE(s, b->padsAt);
	STATE(s, b->driveIrq);
	STATE(s, b->boardId);
	STATE(s, b->shutter);
	STATE(s, b->cableOut);
	STATE(s, b->uart);
	STATE(s, b->coinBox);
	uint8_t slot = (uint8_t) (b->fromDisc | (b->cartridge == &b->cartridges[1]) << 1);
	STATE(s, slot);
	int8_t disc = b->discAt;
	STATE(s, disc);
	if (s->load && s->data && disc != b->discAt && disc >= -1 && disc < arcGame.discCount) putDisc(b, disc);
	for (int k = -1; k < 2; k++) {
		struct Flash* f = k < 0 ? b->flash : b->card[k];
		for (int i = 0; i < (k < 0 ? 8 : b->cardChips[k]); i++) {
			STATE(s, f[i].step);
			STATE(s, f[i].mode);
			STATE(s, f[i].erase);
			if (s->load && s->data) STATE_BOOLS(&f[i].erase);
		}
	}
	for (int i = 0; i < 2; i++) cartridgeState(&b->cartridges[i], s, p->cycles);
	atapiState(&b->drive, s, p->cycles);
	if (b->digital) digitalState(b->digital, s, p->cycles);
	if (b->unit) msuState(p, b->unit, s);
	if (b->motion) motionState(p, b->motion, s);
	if (b->reader) readerState(b->reader, s);
	if (!s->load || !s->data) return;
	b->fromDisc = (slot & 1) && b->cartridges[1].lock != LOCK_NONE;
	b->cartridge = &b->cartridges[(slot & 2) && b->cartridges[1].lock != LOCK_NONE];
	STATE_BOOLS(&b->adc.cs, &b->adc.clock, &b->adc.di, &b->adc.out, &b->h8Clock, &b->stage[0].clock, &b->stage[1].clock, &b->driveIrq);
	STATE_BOOLS(&b->cableOut);
	ds2401Loaded(&b->boardId, p->cycles);
	if (b->shutter > 100) b->shutter = 100;
	if (b->h8At >= b->h8Size) b->h8At = b->h8Size ? b->h8Size - 1 : 0;
	STATE_BOOLS(&b->padAdc.cs, &b->padAdc.clock, &b->padAdc.di, &b->padAdc.out);
	b->adc.wide = false;
	b->padAdc.wide = b->hasPads;
	b->padsAt = stateClamp(b->padsAt, 0, p->cycles);
	for (int i = 0; i < 6; i++) {
		b->padOut[i] = (int32_t) stateClamp(b->padOut[i], 0, PAD_TIME);
		b->padMotor[i] = (int8_t) ((b->padMotor[i] > 0) - (b->padMotor[i] < 0));
	}
	b->clockAt = stateClamp(b->clockAt, 0, p->cycles);
	b->clockBase = stateClamp(b->clockBase, 0, (int64_t) 1 << 36);
	b->clockOff = stateClamp(b->clockOff, -((int64_t) 1 << 36), (int64_t) 1 << 36);
	for (int i = 0; i < 2; i++) if (b->stage[i].answering > STAGE_ANSWER) b->stage[i].answering = 0;
}

// --- its files

struct Settings {
	char magic[8], set[16];
	int64_t clockOff;
	uint8_t nvram[NVRAM_SIZE];
	uint8_t drive[65536];        // its firmware
	uint8_t locks[2][512 + 40];  // each cartridge's chip, in its dump's order
};


int64_t sys573SettingsDirty(const struct Psx* p) {
	if (p->sys573->drive.changed) {
		p->sys573->drive.changed = false;
		p->sys573->settingsDirty = true;
		p->sys573->settingsAt = p->cycles;
	}
	return p->sys573->settingsDirty ? p->cycles - p->sys573->settingsAt + 1 : 0;
}

bool sys573SaveSettings(struct Psx* p, const char* path) {
	struct Sys573* s = p->sys573;
	struct Settings k = { .magic = "573SET1", .clockOff = s->clockOff };
	snprintf(k.set, sizeof k.set, "%s", arcGame.set->name);
	memcpy(k.nvram, s->nvram, NVRAM_SIZE);
	memcpy(k.drive, s->drive.firmware, sizeof k.drive);
	for (int i = 0; i < 2; i++) lockCopy(&s->cartridges[i], k.locks[i]);
	char beside[4096];
	FILE* f = arcFileBegin(path, beside, sizeof beside);
	if (!f || !arcFileFinish(f, fwrite(&k, sizeof k, 1, f) == 1, beside, path)) return false;
	s->settingsDirty = false;
	return true;
}

bool sys573LoadSettings(struct Psx* p, const char* path) {
	struct Sys573* s = p->sys573;
	struct Settings k;
	FILE* f = arqFopen(path, "rb");
	if (!f) return false;
	bool const good = fread(&k, sizeof k, 1, f) == 1 && !memcmp(k.magic, "573SET1", 8) && !strncmp(k.set, arcGame.set->name, sizeof k.set);
	fclose(f);
	if (!good) return false;
	s->clockOff = stateClamp(k.clockOff, -((int64_t) 1 << 36), (int64_t) 1 << 36);
	memcpy(s->nvram, k.nvram, NVRAM_SIZE);
	memcpy(s->drive.firmware, k.drive, sizeof k.drive);
	s->nvram[NVRAM_SIZE - 8] = 0;
	for (int i = 0; i < 2; i++) {
		size_t at = 0, n;
		for (int part = 0; part < 6; part++) {
			uint8_t* b = lockPart(&s->cartridges[i], part, &n);
			if (b) memcpy(b, k.locks[i] + at, n), at += n;
		}
	}
	s->settingsDirty = false;
	return true;
}

// The flash's file: a head, then for each chip a bit for each of its sectors that isn't blank, and those
struct FlashHead {
	char magic[8], set[16];
	uint32_t chips;
};
enum { SECTORS = FLASH_SIZE / FLASH_SECTOR };
_Static_assert(SECTORS == 32, "a sector map is 32 bits");

static struct Flash* chipAt(struct Sys573* s, int n) {
	if (n < 8) return &s->flash[n];
	n -= 8;
	return n < s->cardChips[0] ? &s->card[0][n] : &s->card[1][n - s->cardChips[0]];
}

static bool blankSector(const uint8_t* d) {
	return d[0] == 0xFF && !memcmp(d, d + 1, FLASH_SECTOR - 1);
}

int64_t sys573FlashDirty(const struct Psx* p) {
	return p->sys573->flashDirty ? p->cycles - p->sys573->flashAt + 1 : 0;
}

bool sys573Blank(const struct Psx* p) {
	return blankSector(p->sys573->flash[0].data) && blankSector(p->sys573->flash[1].data);
}

bool sys573SaveFlash(struct Psx* p, const char* path) {
	struct Sys573* s = p->sys573;
	struct FlashHead h = { .magic = "573ROM1", .chips = (uint32_t) (8 + s->cardChips[0] + s->cardChips[1]) };
	snprintf(h.set, sizeof h.set, "%s", arcGame.set->name);
	char beside[4096];
	FILE* f = arcFileBegin(path, beside, sizeof beside);
	if (!f) return false;
	bool good = fwrite(&h, sizeof h, 1, f) == 1;
	for (int i = 0; i < (int) h.chips && good; i++) {
		const uint8_t* d = chipAt(s, i)->data;
		uint32_t map = 0;
		for (int k = 0; k < SECTORS; k++) if (!blankSector(d + k * FLASH_SECTOR)) map |= 1u << k;
		good = fwrite(&map, sizeof map, 1, f) == 1;
		for (int k = 0; k < SECTORS && good; k++) if (map >> k & 1) good = fwrite(d + k * FLASH_SECTOR, FLASH_SECTOR, 1, f) == 1;
	}
	if (!arcFileFinish(f, good, beside, path)) return false;
	s->flashDirty = false;
	return true;
}

bool sys573LoadFlash(struct Psx* p, const char* path) {
	struct Sys573* s = p->sys573;
	struct FlashHead h;
	FILE* f = arqFopen(path, "rb");
	if (!f) return false;
	// (measured first: one that isn't whole changes nothing)
	bool good = fread(&h, sizeof h, 1, f) == 1 && !memcmp(h.magic, "573ROM1", 8) && !strncmp(h.set, arcGame.set->name, sizeof h.set) &&
		h.chips == (uint32_t) (8 + s->cardChips[0] + s->cardChips[1]);
	long const start = ftell(f);
	fseek(f, 0, SEEK_END);
	long const end = ftell(f);
	long at = start;
	for (uint32_t i = 0; i < h.chips && good; i++) {
		uint32_t map;
		good = !fseek(f, at, SEEK_SET) && fread(&map, sizeof map, 1, f) == 1;
		at += (long) sizeof map;
		if (good) for (int k = 0; k < SECTORS; k++) at += map >> k & 1 ? FLASH_SECTOR : 0;
	}
	good = good && at == end && !fseek(f, start, SEEK_SET);
	for (uint32_t i = 0; i < h.chips && good; i++) {
		uint8_t* d = chipAt(s, (int) i)->data;
		uint32_t map;
		good = fread(&map, sizeof map, 1, f) == 1;
		memset(d, 0xFF, FLASH_SIZE);
		for (int k = 0; k < SECTORS && good; k++) if (map >> k & 1) good = fread(d + k * FLASH_SECTOR, FLASH_SECTOR, 1, f) == 1;
	}
	fclose(f);
	s->flashDirty = false;
	fitCartridge(s);
	return good;
}

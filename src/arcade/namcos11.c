/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// What the board does is from MAME's notes (src/mame/namco/namcos11.cpp and ns11prot.cpp, by smf)
#include "namcos11.h"

#include "psx.h"
#include "chips11.h"
#include "namco.h"
#include "sets.h"
#include "sys573.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
	SHARED = 0x8000, CHIP_ROM = 0x4000, WINDOW = 0x100000,
	CHIP_CYCLE = 4,         // of the CPU's: the C76's crystal is 16.9344 MHz, two of its to a cycle
	CHIP_FRAME = CPU_HZ / 60,
};

enum Key { KEY_NONE, KEY_C406, KEY_C409, KEY_C410, KEY_C411, KEY_C430, KEY_C431, KEY_C432, KEY_C442, KEY_C443 };
enum { PORT_SWITCH, PORT_PLAYER1, PORT_PLAYER2, PORT_PLAYER4, PORT_ADC0, PORTS = PORT_ADC0 + 8 };

struct Sys11 {
	struct M37702 chip;
	struct NamcoVoices voices;
	uint8_t shared[SHARED];
	struct NamcoEeprom eeprom;
	int64_t chipAt;    // the CPU's cycle at the C76's cycle 0
	int64_t beatAt;    // and at the C76's next pair of interrupts, 60 a second
	uint8_t bank[8];
	uint8_t bankOver;  // turns over the banks' numbers, on the later ROM board
	uint16_t keyIn[3];
	uint32_t noise;    // what a key chip answers to anything else
	// Not in the state:
	struct M37702Bus bus;
	uint8_t* chipRom;
	const uint8_t* banked;
	uint32_t bankedSize;
	enum Key key;
	bool later, guns, log;
	uint32_t held[4];
	uint8_t analog[8];
	uint16_t gun[4];
};

// (the C76's calls have no argument for whose they are: the one board there is)
static struct Psx* machine;

static int64_t chipNow(const struct Sys11* s) {
	return s->chipAt + s->chip.clock * CHIP_CYCLE;
}

// --- the controls: a port's bits as they rest, but for those of what's held

static uint8_t port(const struct Sys11* s, int n) {
	static const char* const tags[PORTS] = { "SWITCH", "PLAYER1", "PLAYER2", "PLAYER4", "ADC0", "ADC1", "ADC2", "ADC3", "ADC4", "ADC5", "ADC6", "ADC7" };
	return (uint8_t) namcoPort(tags[n], 0xFF, s->held, s->analog[(n - PORT_ADC0) & 7]);
}

// --- the C76's side

static uint16_t chipRead(uint32_t a, uint16_t mask) {
	struct Sys11* s = machine->sys11;
	(void) mask;
	if (a >= 0x2000 && a < 0x3000) {
		return namcoVoicesRead(&s->voices, chipNow(s), (a & 0xFFF) >> 1);
	}
	switch (a) {
	case 0x1000: return port(s, PORT_PLAYER4);
	case 0x1002: return port(s, PORT_SWITCH);
	case 0x1004: return port(s, PORT_PLAYER1);
	case 0x1006: return port(s, PORT_PLAYER2);
	}
	if (a >= 0x510000 && a < 0x520000) return 0x8080;  // (the bowling game waits for bit 7 of something there)
	if (s->log) fprintf(stderr, "sys11: C76 reads %06x at %02x%04x\n", a, s->chip.pg, s->chip.pc);
	return 0;
}

static void chipWrite(uint32_t a, uint16_t v, uint16_t mask) {
	struct Sys11* s = machine->sys11;
	if (a >= 0x2000 && a < 0x3000) {
		namcoVoicesWrite(&s->voices, chipNow(s), (a & 0xFFF) >> 1, v, mask);
	} else if (s->log && a != 0x300000 && a != 0x301000 && a != 0x1000 && a != 0x200000) {
		fprintf(stderr, "sys11: C76 writes %06x = %04x (%04x) at %02x%04x\n", a, v, mask, s->chip.pg, s->chip.pc);
	}
}

static uint8_t chipIn(unsigned n) {
	(void) n;
	return 0xFF;
}
static void chipOut(unsigned n, uint8_t data, uint8_t driven) {
	(void) n, (void) data, (void) driven;
}
static uint16_t chipLevel(unsigned n) {
	return port(machine->sys11, PORT_ADC0 + (int) (n & 7));
}

static void chipTo(struct Psx* p, int64_t now) {
	struct Sys11* s = p->sys11;
	machine = p;
	while (s->beatAt <= now) {
		boardM37702Run(&s->chip, &s->bus, (s->beatAt - s->chipAt) / CHIP_CYCLE);
		boardM37702Ask(&s->chip, M37702_INT0);
		boardM37702Ask(&s->chip, M37702_INT2);
		s->beatAt += CHIP_FRAME;
	}
	int64_t const to = (now - s->chipAt) / CHIP_CYCLE;
	if (to > s->chip.clock) boardM37702Run(&s->chip, &s->bus, to);
	// (its clock is kept small, as the C76's state wants it)
	if (s->chip.clock > 1 << 20) {
		boardM37702Frame(&s->chip, 1 << 20);
		s->chipAt += (int64_t) CHIP_CYCLE << 20;
	}
}

void sys11Run(struct Psx* p) {
	chipTo(p, p->cycles);
}

// --- the key chips: each answers the questions its game asks

static uint16_t digits(uint32_t v, uint32_t high, uint32_t low) {
	return (uint16_t) (v / high % 10 << 8 | v / low % 10);
}

static uint16_t keyRead(struct Sys11* s, unsigned n) {
	uint32_t const a = s->keyIn[0], b = s->keyIn[1], c = s->keyIn[2];
	uint32_t v;
	switch (s->key) {
	case KEY_NONE: break;
	case KEY_C406:
		if (n == 0 && a == 0x1234 && b == 0x5678 && c == 0x000F) return 0x3256;
		break;
	case KEY_C409:
		// (mixes two colors)
		if (n == 7) {
			uint32_t const x = (a - 1) & 31, y = (32 - a) & 31;
			uint32_t out = 0;
			for (int k = 0; k < 15; k += 5) out |= (((b >> k & 31) * x + (c >> k & 31) * y) / 31 & 31) << k;
			return (uint16_t) out;
		}
		break;
	case KEY_C410:
		if (b) break;
		v = a == 0xFFFE ? 410 : a;
		if (n == 1) return (uint16_t) (v % 10);
		if (n == 2) return digits(v, 1000, 100);
		if (n == 3) return digits(v, 10, 10000);
		break;
	case KEY_C411:
		if (b || !(((a == 0 || a == 0x100) && c == 0xFF7F) || a == 0x7256)) break;
		v = a == 0x7256 ? c : 411;
		if (n == 0) return digits(v, 10, 1);
		if (n == 2) return digits(v, 1000, 100);
		if (n == 8) return (uint16_t) (v / 10000);
		break;
	case KEY_C430:
		if (b || !((a == 0xBFFF && c == 0) || c == 0xE296)) break;
		v = c == 0xE296 ? a : 430;
		if (n == 1) return (uint16_t) (v / 10000);
		if (n == 4) return digits(v, 1000, 100);
		if (n == 5) return digits(v, 10, 1);
		break;
	case KEY_C431:
		if (b || !(((a == 0 || a == 0xAB50) && c == 0x7FFF) || a == 0x9E61)) break;
		v = a == 0x9E61 ? c : 431;
		if (n == 0) return digits(v, 10, 1);
		if (n == 4) return digits(v, 1000, 100);
		if (n == 8) return (uint16_t) (v / 10000);
		break;
	case KEY_C432:
		if (a || !(((c == 0 || c == 0xDC) && b == 0xEFFF) || c == 0x2F15)) break;
		v = c == 0x2F15 ? b : 432;
		if (n == 2) return digits(v, 10, 1);
		if (n == 4) return digits(v, 1000, 100);
		if (n == 6) return (uint16_t) (v / 10000);
		break;
	case KEY_C442:
		if (a != 0x20) break;
		if (n == 0 && (b == 0 || b == 0x21)) return 0;
		if (n == 1 && (b == 0x20 || b == 0x3AF2)) return 0;
		if (n == 1 && b == 0x21) return 0xC442;
		break;
	case KEY_C443:
		if (a != 0x20) break;
		if (n == 0 && (b == 0 || b == 0xFFFF || b == 0xFFE0)) return 0x20;
		if (n == 1 && b == 0xFFDF) return 0;
		if (n == 1 && (b == 0xFFFF || b == 0xFFE0)) return 0xC443;
		break;
	}
	s->noise = s->noise * 1103515245u + 12345u;
	if (s->log) fprintf(stderr, "sys11: key read %u after %04x %04x %04x\n", n, a, b, c);
	return (uint16_t) (s->noise >> 16);
}

static void keyWrite(struct Sys11* s, unsigned n, uint16_t v) {
	// (which of its words each of the three questions is)
	static const uint8_t words[][3] = {
		[KEY_NONE] = { 255, 255, 255 }, [KEY_C406] = { 1, 2, 3 }, [KEY_C409] = { 1, 3, 7 }, [KEY_C410] = { 0, 2, 255 }, [KEY_C411] = { 2, 8, 10 },
		[KEY_C430] = { 0, 1, 4 }, [KEY_C431] = { 0, 4, 12 }, [KEY_C432] = { 0, 2, 6 }, [KEY_C442] = { 0, 1, 255 }, [KEY_C443] = { 0, 1, 255 },
	};
	for (int i = 0; i < 3; i++) if (words[s->key][i] == n) s->keyIn[i] = v;
}

// --- the PlayStation's side

uint16_t sys11Read(struct Psx* p, uint32_t a) {
	struct Sys11* s = p->sys11;
	if (a < 0x1F800000) {
		if (s->guns && a >= 0x1F780000 && a < 0x1F780010) {
			unsigned const n = a >> 1 & 7, at = (n >> 2) * 2;
			return (n & 3) == 0 ? s->gun[at] : (n & 3) == 1 ? 0 : (uint16_t) (s->gun[at + 1] + (n & 1));
		}
		if (!s->banked) return 0xFFFF;
		uint32_t const at = (uint32_t) s->bank[a >> 20 & 7] * WINDOW + (a & (WINDOW - 1));
		uint16_t v;
		memcpy(&v, s->banked + at % s->bankedSize, 2);
		return v;
	}
	if (a >= 0x1FA04000 && a < 0x1FA04000 + SHARED) {
		chipTo(p, p->cycles);
		uint16_t v;
		memcpy(&v, s->shared + (a - 0x1FA04000), 2);
		return v;
	}
	if (a >= 0x1FA20000 && a < 0x1FA20020) return keyRead(s, a >> 1 & 15);
	if (a >= 0x1FA30000 && a < 0x1FA31000) {
		return namcoEepromRead(&s->eeprom, p->cycles, a >> 1);
	}
	if (s->log) fprintf(stderr, "sys11: reads %08x at %08x\n", a, p->cpu.pc);
	return 0xFFFF;
}

void sys11Write(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask) {
	struct Sys11* s = p->sys11;
	if (a >= 0x1FA04000 && a < 0x1FA04000 + SHARED) {
		chipTo(p, p->cycles);
		uint16_t was;
		memcpy(&was, s->shared + (a - 0x1FA04000), 2);
		was = (uint16_t) ((was & ~mask) | (v & mask));
		memcpy(s->shared + (a - 0x1FA04000), &was, 2);
	} else if (a >= 0x1FA10020 && a < 0x1FA10030) {
		s->bank[a >> 1 & 7] = (uint8_t) (s->later ? ((v & 0xC0) >> 3 | (v & 7)) ^ s->bankOver : (v & 0xC0) >> 4 | (v & 3));
	} else if (a >= 0x1FA20000 && a < 0x1FA20020) {
		keyWrite(s, a >> 1 & 15, v);
	} else if (a >= 0x1FA30000 && a < 0x1FA31000) {
		if (mask & 0xFF) namcoEepromWrite(&s->eeprom, p->cycles, a >> 1, (uint8_t) v);
	} else if (s->later && a >= 0x1F080000 && a < 0x1F080004) {
		s->bankOver = (uint8_t) ((a >> 1 & 1) * 16);
	} else if (s->log && !(s->guns && a >= 0x1F788000 && a < 0x1F788004) && a != 0x1FB00000 && a != 0x1FBF6000 && a != 0x1F018000) {
		fprintf(stderr, "sys11: writes %08x = %04x at %08x\n", a, v, p->cpu.pc);
	}
}

void sys11Audio(struct Psx* p, int16_t* samples, int n) {
	struct Sys11* s = p->sys11;
	chipTo(p, p->cycles);
	namcoVoicesTo(&s->voices, p->cycles);
	namcoVoicesMix(&s->voices, samples, n);
}

void sys11Input(struct Psx* p, int player, uint32_t held) {
	p->sys11->held[player & 3] = held;
}
void sys11Analog(struct Psx* p, int channel, uint8_t value) {
	p->sys11->analog[channel & 7] = value;
}
bool sys11HasGuns(const struct Psx* p) {
	return p->sys11->guns;
}
void sys11Gun(struct Psx* p, int player, float x, float y) {
	// (its counts from edge to edge, by MAME's notes)
	p->sys11->gun[(player & 1) * 2] = (uint16_t) (0xD8 + x * (0x387 - 0xD8));
	p->sys11->gun[(player & 1) * 2 + 1] = (uint16_t) (0x2C + y * (0x11B - 0x2C));
}

void sys11Reset(struct Psx* p) {
	struct Sys11* s = p->sys11;
	machine = p;
	memset(s->shared, 0, sizeof s->shared);
	memset(s->bank, 0, sizeof s->bank);
	memset(s->keyIn, 0, sizeof s->keyIn);
	s->bankOver = 0;
	s->noise = 1;
	s->chipAt = p->cycles;
	s->beatAt = p->cycles + CHIP_FRAME;
	s->eeprom.busy = 0;
	boardM37702Power(&s->chip, &s->bus);
	namcoVoicesReset(&s->voices, p->cycles);
}

bool sys11Start(struct Psx* p, char* problem, size_t size) {
	static const struct { const char* machine; enum Key key; bool isOld, later, guns; } machines[] = {
		{ "tekken", KEY_C406, true, false, false }, { "tekken2o", KEY_C406, true, false, false }, { "tekken2", KEY_C406, false, false, false },
		{ "souledge", KEY_C409, false, false, false }, { "dunkmnia", KEY_C410, false, false, false }, { "primglex", KEY_C411, false, false, false },
		{ "xevi3dg", KEY_C430, false, false, false }, { "danceyes", KEY_C431, false, false, false }, { "pocketrc", KEY_C432, false, false, false },
		{ "fambowl", KEY_C432, false, false, false }, { "starswep", KEY_C442, false, false, false }, { "myangel3", KEY_C443, false, true, false },
		{ "ptblank2ua", KEY_C443, false, true, true },
	};
	const struct ArcMemory *program = arcMemory("maincpu:rom"), *banked = arcMemory("bankedroms"), *chip = arcMemory("c76"), *samples = arcMemory("c352");
	if (!program || !program->size || !chip || chip->size != 0x80000 || !samples || !samples->size) {
		snprintf(problem, size, "it has no program or sound");
		return false;
	}
	struct Sys11* s = calloc(1, sizeof *s);
	if (!s) return false;
	p->sys11 = s;
	p->board = p->boardHigh = true;
	if (!(s->chipRom = arcChipFile("namcoc76", 0x399FAAC7, CHIP_ROM))) {
		sys11Stop(p);
		snprintf(problem, size, "namcoc76.zip, the program inside its C76, isn't beside it or in the system folder");
		return false;
	}
	bool isOld = false;
	for (size_t i = 0; i < sizeof machines / sizeof *machines; i++) {
		if (strcmp(arcGame.set->machine, machines[i].machine)) continue;
		s->key = machines[i].key;
		s->later = machines[i].later;
		s->guns = machines[i].guns;
		isOld = machines[i].isOld;
	}
	if (banked && banked->size >= WINDOW) {
		s->banked = banked->data;
		s->bankedSize = banked->size;
	}
	s->voices.samples = samples->data;
	s->voices.size = samples->size;
	memset(s->eeprom.data, 0xFF, sizeof s->eeprom.data);
	memset(s->analog, 0x80, sizeof s->analog);
	s->analog[1] = 0x7F;  // (the pedal, up)
	s->bus.readOther = chipRead, s->bus.writeOther = chipWrite, s->bus.in = chipIn, s->bus.out = chipOut, s->bus.level = chipLevel;
	boardM37702Map(&s->bus, 0x4000, 0xBFFF, s->shared, s->shared);
	boardM37702Map(&s->bus, 0xC000, 0xFFFF, s->chipRom, NULL);
	boardM37702Map(&s->bus, 0x080000, 0x0FFFFF, chip->data, NULL);
	boardM37702Map(&s->bus, 0x200000, 0x27FFFF, chip->data, NULL);
	boardM37702Map(&s->bus, 0x280000, 0x2FFFFF, chip->data, NULL);
	s->log = getenv("PSX_ARCLOG") != NULL;
	spuSetBoard(p);
	psxBoardRom(p, program->data, program->size);
	psxRamMegabytes(p, 4);
	p->gpu.rowMask = 1023;  // (2 MB of VRAM; the software renderer at 1x draws it)
	p->gpu.isOld = isOld;
	p->softScale = 1;
	return true;
}

void sys11Stop(struct Psx* p) {
	if (!p->sys11) return;
	spuSetBoard(NULL);
	free(p->sys11->chipRom);
	free(p->sys11);
	p->sys11 = NULL;
	p->board = p->boardHigh = false;
}

void sys11State(struct Psx* p, struct SaveState* s) {
	struct Sys11* b = p->sys11;
	STATE(s, b->chip);
	STATE(s, b->voices.chip);
	STATE(s, b->shared);
	STATE(s, b->chipAt);
	STATE(s, b->voices.at);
	STATE(s, b->beatAt);
	STATE(s, b->eeprom.busy);
	STATE(s, b->eeprom.last);
	STATE(s, b->bank);
	STATE(s, b->bankOver);
	STATE(s, b->keyIn);
	STATE(s, b->noise);
	STATE(s, b->eeprom.data);
	namcoVoicesKept(&b->voices, s);
	if (!s->load || !s->data) return;
	boardM37702Loaded(&b->chip);
	namcoVoicesLoaded(&b->voices, p->cycles);
	namcoEepromLoaded(&b->eeprom, p->cycles);
	// (the C76 ends its instruction: it can be a little ahead)
	b->chipAt = stateClamp(b->chipAt, p->cycles - ((int64_t) CHIP_CYCLE << 22), p->cycles + CHIP_FRAME);
	b->beatAt = stateClamp(b->beatAt, p->cycles - CHIP_FRAME, p->cycles + CHIP_FRAME);
	b->bankOver &= 16;
	for (int i = 0; i < 8; i++) b->bank[i] &= 31;
}

// --- its file

int64_t sys11SettingsDirty(const struct Psx* p) {
	return namcoEepromDirty(&p->sys11->eeprom, p->cycles);
}
bool sys11SaveSettings(struct Psx* p, const char* path) {
	return namcoEepromSave(&p->sys11->eeprom, "NS11SET", path);
}
bool sys11LoadSettings(struct Psx* p, const char* path) {
	return namcoEepromLoad(&p->sys11->eeprom, "NS11SET", path);
}

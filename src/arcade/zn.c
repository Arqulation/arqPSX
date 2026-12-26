/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/zn.h"

#include "arcade/files.h"
#include "arcade/gnet.h"
#include "arcade/namco.h"
#include "arcade/sets.h"
#include "arcade/zn68k.h"
#include "arcade/zndisk.h"
#include "arcade/znfifo.h"
#include "arcade/znfm.h"
#include "arcade/znqsound.h"
#include "arcade/znrax.h"
#include "arcade/znzoom.h"
#include "psx.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
	SELECT_MAIN = 4, SELECT_GAME = 8, SELECT_ANALOG = 0x10, SELECT_BALL = 0x20, SELECT_NONE = 0x8C,
	READY_TIME = 1693,  // the processor's answer is ready 50 us after it's chosen, and after each byte
	WINDOW = 0x800000,
	WATCHDOG_TIME = 5 * 33868800, ATARI_WATCHDOG = 12 * 3386880,
	FRAM = 0x200, SRAM = 0x8000,
};

enum Maker { TECMO, CAPCOM, TAITO_FM, TAITO_ZOOM, RAIZING, ATLUS, VIDEO_SYSTEM, ACCLAIM, ATARI, TAITO_GNET };  // (Taito's FX-1A and FX-1B)

struct Key {
	uint8_t boxes[8][8];  // for each bit of a byte, what each bit of the state turns into when a 0 comes in
	uint8_t state;
	bool fitted;
};

struct Zn {
	enum Maker maker;
	const uint8_t *banked, *country, *fixed;
	uint32_t bankedSize, countrySize, fixedSize;
	struct ZnQsound* qsound;
	struct ZnFm* fm;
	struct ZnZoom* zoom;
	struct Zn68k* m68k;
	struct ZnFifo* fifo;
	struct ZnDisk* disk;
	struct Gnet* gnet;
	struct ZnRax* rax;       // (Acclaim's with ROMs, which has banks and an SRAM too)
	bool diskIrq, guns, vblank;
	uint32_t diskRises;
	uint8_t gun;             // which of the two the screen is seen by, in turns of a frame
	float aim[2][2];
	uint32_t seen;           // where it was seen last, as the GPU tells it
	struct Key keys[2];  // the main board's and the game's
	struct NamcoEeprom eeprom;
	uint8_t fram[FRAM];  // the FX-1B's settings
	uint8_t sram[SRAM];
	uint16_t windows[2];
	int64_t framAt;      // when it changed, if it has since it was kept
	bool framDirty;
	uint32_t held[4];
	uint8_t analog[4];
	bool hasPanel;
	struct ZnPanel panel;
	uint32_t bank;
	int64_t fedAt;  // when the watchdog on Taito's last was: a fall of the bank's bit 5
	uint8_t select, coins;
	uint8_t send[9], at, count;  // the processor's answer: its place, and how many follow the first
	bool log;
};

static bool taito(const struct Zn* s) {
	return s->maker == TAITO_FM || s->maker == TAITO_ZOOM || s->maker == TAITO_GNET;
}

// --- the security chips

static uint8_t through(const uint8_t box[8], uint8_t state) {
	uint8_t r = 0;
	for (int i = 0; i < 8; i++) if (state >> i & 1) r ^= box[i];
	return r;
}

// Each bit's box follows from the one before it: moved along a bit, and each value doubled in the chip's field
static void keyFit(struct Key* k, const struct ArcMemory* m) {
	k->fitted = m && m->size == 8;
	if (!k->fitted) return;
	memcpy(k->boxes[0], m->data, 8);
	for (int n = 1; n < 8; n++) {
		for (int i = 0; i < 8; i++) {
			uint8_t const v = k->boxes[n - 1][(i - 1) & 7];
			k->boxes[n][i] = (uint8_t) (v << 1 | ((v >> 7 ^ v >> 6) & 1));
		}
		k->boxes[n][7] ^= k->boxes[n][0];
	}
}

static uint8_t keyByte(struct Key* k, uint8_t in) {
	static const uint8_t first[8] = { 0xFF, 0xFE, 0xFC, 0xF8, 0xF0, 0xE0, 0xC0, 0x7F };
	uint8_t out = 0;
	k->state = through(first, k->state);
	for (int n = 0; n < 8; n++) {
		out |= k->state & (1 << n);
		if (!(in >> n & 1)) k->state = through(k->boxes[n], k->state);
	}
	return out;
}

// --- the serial port

static bool chosen(const struct Zn* s) {
	return (s->select & SELECT_NONE) == SELECT_NONE;
}

static void choose(struct Psx* p, uint8_t v) {
	struct Zn* s = p->zn;
	uint8_t const was = s->select;
	bool const wasChosen = chosen(s);
	s->select = v;
	for (int i = 0; i < 2; i++) {
		if ((was & SELECT_MAIN << i) && !(v & SELECT_MAIN << i)) s->keys[i].state = 0xFC;
	}
	if (chosen(s) == wasChosen) return;
	s->at = 0;
	p->sio.dsrAt = p->sio.dsrUntil = 0;
	if (!wasChosen) {
		p->sio.dsrAt = p->cycles + READY_TIME;
		psxSchedule(p, p->sio.dsrAt);
	}
}

int znSerial(struct Psx* p, uint8_t in, uint8_t* out) {
	struct Zn* s = p->zn;
	for (int i = 0; i < 2; i++) {
		if (s->keys[i].fitted && !(s->select & SELECT_MAIN << i)) *out &= keyByte(&s->keys[i], in);
	}
	if (!chosen(s)) return 0;
	if (!s->at) {
		memset(s->send, 0, sizeof s->send);
		s->count = s->select & SELECT_ANALOG ? 8 : s->select & SELECT_BALL ? 6 : 1;
		s->send[0] = (uint8_t) (s->count << 4 | (namcoPort("DSW", 0xFF, s->held, 0) & 15));
		if (s->select & SELECT_ANALOG) {
			memset(s->send + 1, 0xFF, 8);
			s->send[1] = (uint8_t) namcoPort("ANALOG1", 0xFF, s->held, s->analog[0]);
			s->send[2] = (uint8_t) namcoPort("ANALOG2", 0xFF, s->held, s->analog[1]);
		} else if (s->select & SELECT_BALL) {  // (how far each has gone since, in 12 bits; the second handle's gear is the smaller)
			int const x = s->analog[2] - 0x80, y = (s->analog[3] - 0x80) * -193 / 256;
			s->send[1] = (uint8_t) x, s->send[3] = (uint8_t) y;
			s->send[2] = (uint8_t) ((x >> 8 & 15) | (y >> 4 & 0xF0));
		}
	}
	*out &= s->at <= s->count && s->at < sizeof s->send ? s->send[s->at] : 0;
	bool const more = s->at < s->count;
	if (s->at < 255) s->at++;
	return more ? READY_TIME : 0;
}

// --- the disk and the guns

static void diskMoved(struct Psx* p) {
	struct Zn* s = p->zn;
	int64_t const next = zndRun(s->disk, p->cycles);
	bool const irq = zndIrq(s->disk);
	if (irq && (!s->diskIrq || zndRises(s->disk) != s->diskRises)) psxIrq(p, IRQ_LIGHTPEN);
	s->diskIrq = irq;
	s->diskRises = zndRises(s->disk);
	if (next != INT64_MAX) psxSchedule(p, next);
}

bool znDmaRead(struct Psx* p, uint32_t address, uint32_t words) {
	struct Zn* s = p->zn;
	if (!s->disk) return false;
	zndRun(s->disk, p->cycles);
	for (uint32_t i = 0; i < words; i++) {
		uint32_t const low = zndWord(s->disk, p->cycles);
		dmaBoardWrite(p, address + i * 4, low | (uint32_t) zndWord(s->disk, p->cycles) << 16);
	}
	diskMoved(p);
	return true;
}

void znAnalog(struct Psx* p, int channel, uint8_t value) {
	if (channel >= 1 && channel <= 4) p->zn->analog[channel - 1] = value;
}

struct ZnPanel* znPanel(struct Psx* p) {
	return p->zn && p->zn->hasPanel ? &p->zn->panel : NULL;
}
// Its rows are chosen with four of the lines that the coin counters are on
static uint8_t panelRead(const struct Zn* s) {
	static const struct { uint8_t line; const char* tag; } rows[4] = { { 4, "KEY0" }, { 8, "KEY1" }, { 0x40, "KEY2" }, { 0x80, "KEY3" } };
	const struct ArcInputList* const list = &arcInputs[arcGame.set->inputs];
	uint8_t v = 0xFF;
	for (int n = 0; n < 4; n++) {
		if (!(s->coins & rows[n].line)) continue;
		v &= (uint8_t) namcoPort(rows[n].tag, 0xFF, s->held, 0);
		for (int i = list->first; i < list->first + list->count; i++) {
			if (strcmp(arcStrings[arcPorts[i].tag], rows[n].tag)) continue;
			for (int k = arcPorts[i].first; k < arcPorts[i].first + arcPorts[i].count; k++) {
				if (arcFields[k].kind == ARC_FIELD_KEY && s->panel.keys >> arcFields[k].number & 1) v &= (uint8_t) ~arcFields[k].mask;
			}
		}
	}
	return v;
}

bool znHasGuns(const struct Psx* p) {
	return p->zn->guns;
}
void znGun(struct Psx* p, int player, float x, float y) {
	p->zn->aim[player & 1][0] = x, p->zn->aim[player & 1][1] = y;
}
void znVblank(struct Psx* p, bool in) {
	struct Zn* s = p->zn;
	bool const was = s->vblank;
	s->vblank = in;
	if (!s->guns || !in || was) return;  // (it's told more than once)
	s->gun ^= 1;
	float const x = s->aim[s->gun][0], y = s->aim[s->gun][1];
	// (the GPU's counts from edge to edge, by MAME's notes; a gun that points elsewhere sees nothing)
	if (x > 0 && x < 1 && y > 0 && y < 1) s->seen = (uint32_t) (0x393 + x * (0xCB2 - 0x393)) | (uint32_t) (0x2D + y * (0x217 - 0x2D)) << 16;
}
uint32_t znSeen(const struct Psx* p) {
	return p->zn->seen;
}
void znUnseen(struct Psx* p) {
	p->zn->seen = 0;
}

// --- the bus

uint16_t znRead(struct Psx* p, uint32_t a) {
	static const char* const ports[8] = { "P1", "P2", "SERVICE", "SYSTEM", "P3", "P4" };
	struct Zn* s = p->zn;
	if (s->gnet && gnetOurs(a)) return gnetRead(s->gnet, p->cycles, a, p->boardLanes);
	if (s->disk && zndOurs(s->disk, a)) {
		uint16_t const v = zndRead(s->disk, p->cycles, a, p->boardLanes);
		diskMoved(p);
		return v;
	}
	if (s->rax && a < 0x1F800000) {
		uint32_t const at = a & (WINDOW - 1);
		if (at >= 0x200000 && !s->windows[0]) return at < 0x200000 + SRAM ? (uint16_t) (s->sram[at - 0x200000] | s->sram[at - 0x200000 + 1] << 8) : 0xFFFF;
		// (2 MB of the ROMs by the first, and 6 by the second)
		uint32_t const v = s->windows[at >= 0x200000], bank = (v & 7) << 1 | ((v >> 4 & 1) ^ (at >= 0x200000));
		uint32_t const from = bank * 0x200000 + (at < 0x200000 ? at : at - 0x200000);
		return from + 1 < s->bankedSize ? (uint16_t) (s->banked[from] | s->banked[from + 1] << 8) : 0xFFFF;
	}
	if (s->rax && a == 0x1FBFFF08) return 0x400;
	if (s->rax && a == 0x1FBFFF80) return znrTake(s->rax, p->cycles);
	if (a < 0x1F800000) {
		if (s->fixed) {
			uint32_t const from = a & (WINDOW - 1);
			return from + 1 < s->fixedSize ? (uint16_t) (s->fixed[from] | s->fixed[from + 1] << 8) : 0xFFFF;
		}
		uint32_t at = (taito(s) ? s->bank & 3 : s->bank) * WINDOW + (a & (WINDOW - 1));
		// (Capcom's has its first 4 MB always there, and 4 of the rest after them)
		if (s->maker == CAPCOM) at = a & 0x400000 ? 0x400000 * (s->bank + 1) + (a & 0x3FFFFF) : a & 0x3FFFFF;
		return at + 1 < s->bankedSize ? (uint16_t) (s->banked[at] | s->banked[at + 1] << 8) : 0xFFFF;
	}
	if (a >= 0x1FAF0000 && a < 0x1FAF0800) {
		return (uint16_t) (namcoEepromRead(&s->eeprom, p->cycles, a) | namcoEepromRead(&s->eeprom, p->cycles, a + 1) << 8);
	}
	if (s->maker == VIDEO_SYSTEM && a >= 0x1FB00000) {
		uint32_t const at = s->bank * 0x100000 + (a & 0xFFFFF);
		return at + 1 < s->bankedSize ? (uint16_t) (s->banked[at] | s->banked[at + 1] << 8) : 0xFFFF;
	}
	if (s->maker == CAPCOM && a >= 0x1FB80000) {
		uint32_t const at = a & 0x7FFFF;
		return at + 1 < s->countrySize ? (uint16_t) (s->country[at] | s->country[at + 1] << 8) : 0xFFFF;
	}
	if (s->fm && a == 0x1FB80002) return znfRead(s->fm, p->cycles);
	if (s->fifo && a == 0x1FB00000) return (uint16_t) (0xFF00 | znoTake(s->fifo, p->cycles));
	if (s->fifo && a == 0x1FB00002) return (uint16_t) (znoStatus(s->fifo, p->cycles) << 8 | 0xFF);
	if (s->maker == TAITO_ZOOM && a >= 0x1FB00000 && a < 0x1FB00400) return s->fram[a >> 1 & (FRAM - 1)];
	if (s->zoom && a >= 0x1FBE0000 && a < 0x1FBE0200) return znzRead(s->zoom, p->cycles, (uint8_t) (a >> 1));
	if ((s->zoom || s->gnet) && a == 0x1FBC0000) return 0;
	switch (a) {
	case 0x1FB40010: if (s->maker == CAPCOM) return (uint16_t) namcoPort("KICK1", 0xFF, s->held, 0); break;
	case 0x1FB40020: if (s->maker == CAPCOM) return (uint16_t) namcoPort("KICK2", 0xFF, s->held, 0); break;
	case 0x1FA00200:
		if (s->guns) return (uint16_t) ((namcoPort("SERVICE", 0xFF, s->held, 0) & ~8u) | (s->gun ? 0 : 8));
		return (uint16_t) namcoPort("SERVICE", 0xFF, s->held, 0);
	case 0x1FA10100:
		if (s->hasPanel) return panelRead(s);
		return (uint16_t) namcoPort("P4", 0xFF, s->held, 0);
	case 0x1FA00000: case 0x1FA00100: case 0x1FA00300: case 0x1FA10000:
		return (uint16_t) namcoPort(ports[(a >> 14 & 4) | (a >> 8 & 3)], 0xFF, s->held, 0);
	// (the board's own number, 1; 2 MB of VRAM or 1; and 4 MB of RAM)
	case 0x1FA10200: return 0x61 | (p->gpu.rowMask == 1023 ? 8 : 0);
	case 0x1FA10300: return s->select;
	case 0x1FA20000: return s->coins;
	}
	if (s->log && (a & ~0x1000Eu) != 0x1FA40000 && (a & ~0xEu) != 0x1FA30000) fprintf(stderr, "zn: reads %08x at %08x\n", a, p->cpu.pc);
	return a >= 0x1FA30000 && a < 0x1FA40004 ? 0 : 0xFFFF;
}

void znWrite(struct Psx* p, uint32_t a, uint16_t v, uint16_t mask) {
	struct Zn* s = p->zn;
	if (s->maker == ATARI && a >= 0x1F000000 && a < 0x1F000004) s->fedAt = p->cycles;
	if (s->gnet && gnetOurs(a)) {
		gnetWrite(s->gnet, p->cycles, a, v, mask);
		if (a != 0x1FB40000 || !(mask & 0xFF)) return;
		if (s->bank & 0x20 && !(v & 0x20)) s->fedAt = p->cycles;
		if (s->zoom && s->bank & 0x10 && !(v & 0x10)) gnetReadable(s->gnet);
		if (s->zoom) znzHold(s->zoom, p->cycles, v & 0x10);
		s->bank = v & 0xFF;
		return;
	}
	if (s->disk && zndOurs(s->disk, a)) {
		zndWrite(s->disk, p->cycles, a, v, mask);
		diskMoved(p);
		return;
	}
	if (s->rax && a >= 0x1F200000 && a < 0x1F200000 + SRAM) {
		for (int i = 0; i < 2; i++) {
			uint8_t* const at = &s->sram[a - 0x1F200000 + (uint32_t) i];
			uint8_t const b = (uint8_t) (v >> 8 * i);
			if (mask >> 8 * i & 0xFF && *at != b) *at = b, s->framAt = p->cycles, s->framDirty = true;
		}
		return;
	}
	if (s->rax && (a == 0x1FBFFF00 || a == 0x1FBFFF02)) {
		s->windows[a >> 1 & 1] = v & mask;
		return;
	}
	if (s->rax && a == 0x1FBFFF80) {
		znrSend(s->rax, p->cycles, v);
		return;
	}
	if (a >= 0x1FAF0000 && a < 0x1FAF0800) {
		if (mask & 0xFF) namcoEepromWrite(&s->eeprom, p->cycles, a, (uint8_t) v);
		if (mask >> 8) namcoEepromWrite(&s->eeprom, p->cycles, a + 1, (uint8_t) (v >> 8));
	} else if (a == 0x1FA10300 && (mask & 0xFF)) {
		sioRead(p, 0x1F801044, 2);  // (what it has sent by now)
		choose(p, (uint8_t) v);
		if (s->maker == RAIZING) s->bank = v & 3;
	} else if (a == 0x1FA20000 && (mask & 0xFF)) {
		s->coins = (uint8_t) v;
	} else if (s->maker == TECMO && a == 0x1FB00006 && (mask & 0xFF)) {
		s->bank = v & 0xFF;
	} else if (s->maker == VIDEO_SYSTEM && a == 0x1FB00000 && (mask & 0xFF)) {
		s->bank = v & 0xFF;
	} else if (s->maker == ATLUS && a == 0x1FB00002 && (mask & 0xFF)) {
		s->bank = v & 3;
	} else if (s->fifo && a == 0x1FB00000 && (mask & 0xFF)) {
		znoSend(s->fifo, p->cycles, (uint8_t) v);
	} else if (s->m68k && a == 0x1FB00000) {
		zn6Send(s->m68k, p->cycles, v & mask);
	} else if (s->m68k && s->maker == RAIZING && a == 0x1FB00004) {
		zn6Ask(s->m68k, p->cycles);
	} else if (s->maker == CAPCOM && a == 0x1FB00000 && (mask & 0xFF)) {
		s->bank = v & 15;
	} else if (s->maker == CAPCOM && a == 0x1FB60000 && (mask & 0xFF)) {
		if (s->qsound) znqSend(s->qsound, p->cycles, (uint8_t) v);
	} else if (taito(s) && a == 0x1FB40000 && (mask & 0xFF)) {
		if (s->bank & 0x20 && !(v & 0x20)) s->fedAt = p->cycles;
		s->bank = v & 0x23;
	} else if (s->fm && a == 0x1FB80000 && (mask & 0xFF)) {
		znfPlace(s->fm, p->cycles, (uint8_t) v);
	} else if (s->fm && a == 0x1FB80002 && (mask & 0xFF)) {
		znfWrite(s->fm, p->cycles, (uint8_t) v);
	} else if (s->maker == TAITO_ZOOM && a >= 0x1FB00000 && a < 0x1FB00400) {
		uint8_t* const at = &s->fram[a >> 1 & (FRAM - 1)];
		if ((mask & 0xFF) && *at != (uint8_t) v) *at = (uint8_t) v, s->framAt = p->cycles, s->framDirty = true;
	} else if (s->zoom && a >= 0x1FBE0000 && a < 0x1FBE0200) {
		if (mask & 0xFF) znzWrite(s->zoom, p->cycles, (uint8_t) (a >> 1), (uint8_t) v);
	} else if (s->zoom && a == 0x1FBA0000) {
		znzAsk(s->zoom, p->cycles);
	} else if (s->zoom && a == 0x1FB80000) {
		znzLevel(s->zoom, p->cycles, v);
	} else if (s->zoom && a == 0x1FB80002) {
		znzPlace(s->zoom, (uint8_t) v);
	} else if (s->log && (a & ~2u) != 0x1FA30000 && a != 0x1FBFFF12) {
		fprintf(stderr, "zn: writes %08x = %04x at %08x\n", a, v, p->cpu.pc);
	}
}

bool znExpired(const struct Psx* p) {
	// (a DS1232 waits 250 to 1200 ms, 600 as a rule, and the BIOS needs longer than that to test itself)
	// (the faster modes let four times as long go by, for a CPU set slower than it is)
	if (p->zn->gnet && gnetWritten(p->zn->gnet, p->cycles)) return true;
	if (p->zn->maker == ATARI) return p->cycles - p->zn->fedAt > (p->mode == MODE_EXACT ? ATARI_WATCHDOG : 4 * (int64_t) ATARI_WATCHDOG);
	// (Fast's CPU takes longer over tight loops than the real one: loading that needs 3.3 s in Exact needs 5.8)
	return taito(p->zn) && p->cycles - p->zn->fedAt > (p->mode == MODE_FAST ? 2 * WATCHDOG_TIME : WATCHDOG_TIME);
}

void znRun(struct Psx* p) {
	if (p->zn->qsound) znqRun(p->zn->qsound, p->cycles);
	if (p->zn->fm) znfRun(p->zn->fm, p->cycles);
	if (p->zn->zoom) znzRun(p->zn->zoom, p->cycles);
	if (p->zn->m68k) zn6Run(p->zn->m68k, p->cycles);
	if (p->zn->fifo) znoRun(p->zn->fifo, p->cycles);
	if (p->zn->rax) znrRun(p->zn->rax, p->cycles);
	if (p->zn->disk) diskMoved(p);
}
void znAudio(struct Psx* p, int16_t* samples, int n) {
	if (!p->zn->qsound && !p->zn->fm && !p->zn->zoom && !p->zn->m68k && !p->zn->fifo && !p->zn->rax) return;
	// (beside a board's own sound, the PlayStation's own sound is at 0.35 of its level, or 0.3, by MAME's notes)
	int const level = p->zn->zoom ? 77 : 90;
	for (int i = 0; i < n * 2; i++) samples[i] = (int16_t) (samples[i] * level / 256);
	if (p->zn->qsound) znqMix(p->zn->qsound, p->cycles, samples, n);
	if (p->zn->fm) znfMix(p->zn->fm, p->cycles, samples, n);
	if (p->zn->zoom) znzMix(p->zn->zoom, p->cycles, samples, n);
	if (p->zn->m68k) zn6Mix(p->zn->m68k, p->cycles, samples, n);
	if (p->zn->fifo) znoMix(p->zn->fifo, p->cycles, samples, n);
	if (p->zn->rax) znrMix(p->zn->rax, p->cycles, samples, n);
}

void znInput(struct Psx* p, int player, uint32_t held) {
	p->zn->held[player & 3] = held;
}

// --- starting it, and what's kept

void znReset(struct Psx* p) {
	struct Zn* s = p->zn;
	s->bank = s->gnet ? 0x10 : 0;
	s->fedAt = p->cycles;
	s->select = s->coins = s->at = s->count = 0;
	for (int i = 0; i < 2; i++) s->keys[i].state = 0xFC;
	s->eeprom.busy = 0;
	if (s->qsound) znqReset(s->qsound, p->cycles);
	if (s->fm) znfReset(s->fm, p->cycles);
	if (s->zoom) znzReset(s->zoom, p->cycles);
	if (s->m68k) zn6Reset(s->m68k, p->cycles);
	if (s->fifo) znoReset(s->fifo, p->cycles);
	if (s->disk) zndReset(s->disk, p->cycles);
	if (s->gnet) gnetReset(s->gnet, p->cycles);
	if (s->rax) znrReset(s->rax, p->cycles);
	s->windows[0] = s->windows[1] = 0;
	s->diskIrq = false;
	s->diskRises = 0;
	s->gun = 0, s->seen = 0;
	s->vblank = false;
}

bool znStart(struct Psx* p, char* problem, size_t size) {
	const struct ArcMemory *program = arcMemory("maincpu:rom"), *banked = arcMemory("bankedroms");
	if (!banked) banked = arcMemory("roms");  // (Atari's)
	bool const isGnet = arcMemory("firm") != NULL;
	if (!program || !program->size || (!isGnet && (!banked || !banked->size))) {
		snprintf(problem, size, "it has no program");
		return false;
	}
	static const struct { const char* machine; enum Maker maker; int megabytes, clock; } machines[] = {
		{ "coh1002m", TECMO, 2, 100 }, { "coh1002ml", TECMO, 2, 100 }, { "cbaj", TECMO, 2, 100 },
		{ "coh1000c", CAPCOM, 1, 100 }, { "coh1002c", CAPCOM, 2, 100 }, { "coh3002c", CAPCOM, 2, 148 },
		{ "coh1000ta", TAITO_FM, 1, 100 }, { "coh1000tb", TAITO_ZOOM, 1, 100 }, { "coh1002tb", TAITO_ZOOM, 2, 100 },
		{ "coh1002e", RAIZING, 2, 100 }, { "coh1001l", ATLUS, 2, 100 }, { "coh1002v", VIDEO_SYSTEM, 2, 100 },
		{ "jdredd", ACCLAIM, 2, 100 }, { "nbajamex", ACCLAIM, 2, 100 }, { "coh1000w", ATARI, 2, 100 },
		{ "coh1002t", TAITO_GNET, 2, 100 }, { "mawasunda", TAITO_GNET, 2, 100 }, { "coh3002t", TAITO_GNET, 2, 148 },
		{ "coh3002t_t1", TAITO_GNET, 2, 148 }, { "coh3002t_t2", TAITO_GNET, 2, 148 }, { "coh3002t_cf", TAITO_GNET, 2, 148 }, { "coh3002t_bl", TAITO_GNET, 2, 148 },
	};
	size_t kind = 0;
	while (kind < sizeof machines / sizeof *machines && strcmp(arcGame.set->machine, machines[kind].machine)) kind++;
	if (kind == sizeof machines / sizeof *machines) {
		snprintf(problem, size, "its ROM board isn't emulated yet");
		return false;
	}
	struct Zn* s = calloc(1, sizeof *s);
	if (!s) return false;
	p->zn = s;
	p->board = p->boardHigh = true;
	s->maker = machines[kind].maker;
	if (!isGnet) s->banked = banked->data, s->bankedSize = banked->size;
	const struct ArcMemory* country = arcMemory("countryrom");
	if (country && country->size) {
		s->country = country->data, s->countrySize = country->size;
		p->boardCode = country->data, p->boardCodeAt = 0x1FB80000, p->boardCodeSize = country->size;
	}
	if (s->maker == CAPCOM) s->qsound = znqCreate(p->cycles);
	if (s->maker == TAITO_FM) s->fm = znfCreate(p->cycles);
	if (s->maker == TAITO_ZOOM) s->zoom = znzCreate(p->cycles);
	if (s->maker == RAIZING || s->maker == ATLUS) s->m68k = zn6Create(p->cycles, s->maker == ATLUS);
	if (s->maker == TECMO) s->fifo = znoCreate(p->cycles);
	const struct ArcMemory* fixed = arcMemory("fixedroms");
	if (s->maker == VIDEO_SYSTEM && fixed) s->fixed = fixed->data, s->fixedSize = fixed->size;
	if (s->maker == ACCLAIM) s->rax = znrCreate(p->cycles);
	s->guns = s->maker == ACCLAIM && !s->rax;
	for (int i = 0; i < 2; i++) s->aim[i][0] = s->aim[i][1] = 0.5f;
	if (s->guns || s->maker == ATARI) {
		if (!arcGame.discCount) snprintf(problem, size, "its hard disk isn't there");
		else s->disk = zndCreate(arcGame.discs[0], p->cycles, s->maker == ATARI, problem, size);
		if (!s->disk) {
			free(s);
			p->zn = NULL;
			p->board = p->boardHigh = false;
			return false;
		}
	}
	if (isGnet) {
		if (!arcGame.discCount) snprintf(problem, size, "its card isn't there: this set is only the board's BIOS");
		else s->gnet = gnetCreate(arcGame.discs[0], p->cycles, p->mode == MODE_EXACT, problem, size);
		if (!s->gnet) {
			free(s);
			p->zn = NULL;
			p->board = p->boardHigh = false;
			return false;
		}
		if (strcmp(arcGame.set->init, "nozoom")) s->zoom = gnetZoom(s->gnet, p->cycles);  // (some games leave it alone)
	}
	memset(s->analog, 0x80, sizeof s->analog);
	const struct ArcInputList* const inputs = &arcInputs[arcGame.set->inputs];
	for (int i = inputs->first; i < inputs->first + inputs->count; i++) s->hasPanel |= !strcmp(arcStrings[arcPorts[i].tag], "KEY0");
	keyFit(&s->keys[0], arcMemory("cat702_1"));
	keyFit(&s->keys[1], arcMemory("cat702_2"));
	memset(s->eeprom.data, 0xFF, sizeof s->eeprom.data);
	memset(s->fram, 0xFF, sizeof s->fram);
	memset(s->sram, 0xFF, sizeof s->sram);
	const struct ArcMemory* settings = arcMemory("at28c16");
	if (settings && settings->size == sizeof s->eeprom.data) memcpy(s->eeprom.data, settings->data, sizeof s->eeprom.data);
	s->log = getenv("PSX_ARCLOG") != NULL;
	spuSetBoard(p);
	psxBoardRom(p, program->data, program->size);
	if (s->maker == ATARI) p->boardCode = s->banked, p->boardCodeAt = 0x1F000000, p->boardCodeSize = s->bankedSize;  // (it runs from its ROM)
	psxRamMegabytes(p, s->maker == ATARI ? 8 : 4);
	if (machines[kind].megabytes == 2) p->gpu.rowMask = 1023;  // (2 MB of VRAM; the software renderer at 1x draws it)
	p->softScale = 1;
	p->boardClock = p->cpuClock = machines[kind].clock;  // (the ZN-2's CPU runs at 50 MHz)
	return true;
}

void znStop(struct Psx* p) {
	if (!p->zn) return;
	spuSetBoard(NULL);
	znqDestroy(p->zn->qsound);
	znfDestroy(p->zn->fm);
	znzDestroy(p->zn->zoom);
	zn6Destroy(p->zn->m68k);
	znoDestroy(p->zn->fifo);
	zndDestroy(p->zn->disk);
	znrDestroy(p->zn->rax);
	gnetDestroy(p->zn->gnet);
	p->boardClock = 0;
	p->boardCodeSize = 0;
	p->cpuClock = 100;
	free(p->zn);
	p->zn = NULL;
	p->board = p->boardHigh = false;
}

void znState(struct Psx* p, struct SaveState* s) {
	struct Zn* b = p->zn;
	STATE(s, b->keys[0].state);
	STATE(s, b->keys[1].state);
	STATE(s, b->eeprom.data);
	STATE(s, b->eeprom.busy);
	STATE(s, b->eeprom.last);
	STATE(s, b->bank);
	STATE(s, b->fedAt);
	STATE(s, b->select);
	STATE(s, b->coins);
	STATE(s, b->send);
	STATE(s, b->at);
	STATE(s, b->count);
	if (b->qsound) znqState(b->qsound, s, p->cycles);
	if (b->fm) znfState(b->fm, s, p->cycles);
	if (b->gnet) {
		gnetState(b->gnet, s, p->cycles);
		STATE(s, b->panel);
	}
	if (b->zoom) {
		STATE(s, b->fram);
		znzState(b->zoom, s, p->cycles);
	}
	if (b->m68k) zn6State(b->m68k, s, p->cycles);
	if (b->fifo) znoState(b->fifo, s, p->cycles);
	if (b->rax) {
		STATE(s, b->sram);
		STATE(s, b->windows);
		znrState(b->rax, s, p->cycles);
	}
	if (b->disk) {
		zndState(b->disk, s, p->cycles);
		STATE(s, b->diskIrq);
		STATE(s, b->diskRises);
		STATE(s, b->gun);
		STATE(s, b->vblank);
		STATE(s, b->seen);
	}
	if (!s->load || !s->data) return;
	b->bank &= 0xFF;
	b->fedAt = stateClamp(b->fedAt, 0, p->cycles);
	namcoEepromLoaded(&b->eeprom, p->cycles);
	STATE_BOOLS(&b->diskIrq);
	STATE_BOOLS(&b->vblank);
	b->gun &= 1;
}

// --- the settings: the EEPROM's, and after them the FRAM's on the FX-1B, or what was written to a disk

struct KeptFram {
	char magic[8], set[16];
	uint8_t eeprom[NAMCO_EEPROM], fram[FRAM];
};

static const char* keptAs(const struct Zn* s) {
	return s->disk ? "ZNDISK" : s->gnet ? "ZNGNET" : s->rax ? "ZNSRAM" : "ZNFRAM";
}

int64_t znSettingsDirty(const struct Psx* p) {
	const struct Zn* s = p->zn;
	int64_t const fram = s->framDirty ? p->cycles - s->framAt + 1 : 0, eeprom = namcoEepromDirty(&s->eeprom, p->cycles);
	int64_t const disk = s->disk ? zndDirty(s->disk, p->cycles) : s->gnet ? gnetCardDirty(s->gnet, p->cycles) : 0, more = fram > disk ? fram : disk;
	return more > eeprom ? more : eeprom;
}
bool znSaveSettings(struct Psx* p, const char* path) {
	struct Zn* s = p->zn;
	if (s->maker != TAITO_ZOOM && !s->disk && !s->rax && !s->gnet) return namcoEepromSave(&s->eeprom, "ZNSET", path);
	struct KeptFram k;
	memset(&k, 0, sizeof k);
	snprintf(k.magic, sizeof k.magic, "%s", keptAs(s));
	snprintf(k.set, sizeof k.set, "%s", arcGame.set->name);
	memcpy(k.eeprom, s->eeprom.data, sizeof k.eeprom);
	memcpy(k.fram, s->fram, sizeof k.fram);
	char beside[4096];
	FILE* f = arcFileBegin(path, beside, sizeof beside);
	if (!f || !arcFileFinish(f, fwrite(&k, sizeof k, 1, f) == 1 && (!s->disk || zndSave(s->disk, f)) && (!s->gnet || gnetSaveCard(s->gnet, f))
		&& (!s->rax || fwrite(s->sram, sizeof s->sram, 1, f) == 1), beside, path)) return false;
	s->eeprom.dirty = s->framDirty = false;
	return true;
}
bool znLoadSettings(struct Psx* p, const char* path) {
	struct Zn* s = p->zn;
	if (s->maker != TAITO_ZOOM && !s->disk && !s->rax && !s->gnet) return namcoEepromLoad(&s->eeprom, "ZNSET", path);
	struct KeptFram k;
	FILE* f = arqFopen(path, "rb");
	if (!f) return false;
	bool const good = fread(&k, sizeof k, 1, f) == 1 && !strncmp(k.magic, keptAs(s), sizeof k.magic) && !strncmp(k.set, arcGame.set->name, sizeof k.set)
		&& (!s->disk || zndLoad(s->disk, f)) && (!s->gnet || gnetLoadCard(s->gnet, f)) && (!s->rax || fread(s->sram, sizeof s->sram, 1, f) == 1);
	fclose(f);
	if (!good) return false;
	memcpy(s->eeprom.data, k.eeprom, sizeof k.eeprom);
	memcpy(s->fram, k.fram, sizeof k.fram);
	s->eeprom.dirty = s->framDirty = false;
	return true;
}

int64_t znFlashDirty(const struct Psx* p) {
	return p->zn->gnet ? gnetFlashDirty(p->zn->gnet, p->cycles) : 0;
}
bool znSaveFlash(struct Psx* p, const char* path) {
	return p->zn->gnet && gnetSaveFlash(p->zn->gnet, path);
}
bool znLoadFlash(struct Psx* p, const char* path) {
	return p->zn->gnet && gnetLoadFlash(p->zn->gnet, path);
}
bool znBlank(const struct Psx* p) {
	return p->zn->gnet && gnetBlank(p->zn->gnet);
}

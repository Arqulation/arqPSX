/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/ns10mp3.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arcade/tmp95c061.h"
#include "audio/dr_mp3.h"
#include "psx.h"

// What the board does was read from MAME's notes on it.

enum { MCU_RAM = 0x800000, BANK_SIZE = 0x20000, SAMPLE = 768, INPUT = 0x1000, RING = 8192 };  // (768 CPU cycles to a sample at 44100 Hz)

struct Ns10Mp3 {
	uint8_t* ram;
	struct Tmp95Bus bus;
	bool log;

	// from here on it's all in a state
	struct Tmp95 mcu;
	int64_t at;                  // the CPU's cycle at the processor's cycle 0
	bool runs, busy, streams, fed;
	uint16_t bank;
	uint16_t latches[3];         // the program keeps lamps' or switches' bits in them
	uint16_t analog[2];
	uint8_t p7, pa;
	bool clocked;                // the decoder's serial line, and what has come over it
	uint8_t bits, shift, command;
	bool second;
	int gain[2];                 // 4096: as it is

	drmp3dec decoder;
	uint8_t input[INPUT];
	int held;
	bool stuck;                  // nothing to be decoded until more comes
	int16_t pcm[DRMP3_MAX_SAMPLES_PER_FRAME];
	int pcmFrames, channels, rate;
	uint32_t pcmAt, phase;
	int64_t madeTo;              // the cycle its sound is made up to
	int16_t ring[RING][2];
	uint32_t made, taken;
};

// (the chip's calls have no argument for whose they are: the one board there is)
static struct Ns10Mp3* board;

static void restart(struct Ns10Mp3* m) {
	drmp3dec_init(&m->decoder);
	m->held = 0;
	m->stuck = false;
	m->pcmFrames = 0;
	m->pcmAt = m->phase = 0;
}

static bool decode(struct Ns10Mp3* m) {
	for (int tries = 0; tries < 16 && !m->stuck && m->held; tries++) {
		drmp3dec_frame_info info;
		memset(&info, 0, sizeof info);
		int const n = drmp3dec_decode_frame(&m->decoder, m->input, m->held, m->pcm, &info);
		int used = info.frame_bytes < m->held ? info.frame_bytes : m->held;
		if (!used) {
			if (m->held < INPUT) {
				m->stuck = true;
				break;
			}
			used = 1;
		}
		m->held -= used;
		memmove(m->input, m->input + used, (size_t) m->held);
		if (n <= 0) continue;
		m->pcmFrames = n;
		m->pcmAt = 0;
		m->channels = info.channels;
		m->rate = info.sample_rate ? info.sample_rate : 44100;
		return true;
	}
	return false;
}
static void sound(struct Ns10Mp3* m, int64_t now) {
	while (m->madeTo + SAMPLE <= now) {
		m->madeTo += SAMPLE;
		int v[2] = { 0, 0 };
		if (m->streams && (m->pcmFrames || decode(m))) {
			const int16_t* const s = m->pcm + m->pcmAt * (uint32_t) m->channels;
			v[0] = s[0] * m->gain[0] >> 12;
			v[1] = s[m->channels - 1] * m->gain[1] >> 12;
			for (m->phase += (uint32_t) m->rate; m->phase >= 44100; m->phase -= 44100) m->pcmAt++;
			if (m->pcmAt >= (uint32_t) m->pcmFrames) m->pcmFrames = 0;
		}
		int16_t* const o = m->ring[m->made++ & (RING - 1)];
		o[0] = (int16_t) v[0], o[1] = (int16_t) v[1];
		if (m->made - m->taken > RING) m->taken = m->made - RING;
	}
}

// --- what the board's processor sees

static int64_t mcuNow(const struct Ns10Mp3* m) {
	return m->at + m->mcu.clock * 147 / 220;  // (50.7 MHz, as measured)
}
static uint8_t* mcuMemory(uint32_t a) {
	return a >= MCU_RAM ? board->ram + (a - MCU_RAM) : NULL;
}
static uint8_t mcuRead(uint32_t a) {
	uint16_t v = 0;
	switch (a & ~1u) {
	case 0x100000: v = board->latches[0]; break;
	case 0x100002: v = 0xFFFF; break;  // (its switches: the 4th has it write what it does to its serial line)
	case 0x100004: v = board->latches[1]; break;
	case 0x10000E: case 0x10001E: case 0x10002E: v = 1; break;
	case 0x100010: v = board->latches[2]; break;
	case 0x100032: v = board->streams; break;
	}
	return (uint8_t) (a & 1 ? v >> 8 : v);
}
static void latch(uint16_t* to, uint32_t a, uint8_t v) {
	*to = (uint16_t) (a & 1 ? (*to & 0xFF) | v << 8 : (*to & 0xFF00) | v);
}
static void mcuWrite(uint32_t a, uint8_t v) {
	struct Ns10Mp3* const m = board;
	switch (a) {
	case 0x100000: case 0x100001: latch(&m->latches[0], a, v); break;
	case 0x100004: case 0x100005: latch(&m->latches[1], a, v); break;
	case 0x100008: m->busy = false; break;
	case 0x100010: case 0x100011: latch(&m->latches[2], a, v); break;
	case 0x100030:
		sound(m, mcuNow(m));
		if (m->held == INPUT) memmove(m->input, m->input + 1, INPUT - 1), m->held--;
		m->input[m->held++] = v;
		m->stuck = false;
		m->fed = true;
		break;
	case 0x100032:
		sound(m, mcuNow(m));
		if (m->streams && !(v & 1)) restart(m);
		m->streams = v & 1;
		break;
	}
}
static uint8_t mcuIn(unsigned port) {
	struct Ns10Mp3* const m = board;
	switch (port) {
	case TMP95_P7: return m->p7 & 0xFE;  // (bit 0: the decoder's answers, all 0: no error)
	case TMP95_PA: return m->pa;
	case TMP95_PB: {
		sound(m, mcuNow(m));
		bool const wants = !m->fed && m->held < INPUT;
		m->fed = false;
		return wants;
	}
	default: return 0;
	}
}
static void decoderTold(struct Ns10Mp3* m, uint8_t command, uint8_t value) {
	if (m->log) fprintf(stderr, "mp3: command %02x %02x\n", command, value);
	if (command != 0x13 && command != 0x15) return;
	// (the volumes: a decibel less with each step, it seems, and nothing from 4C on)
	static const double step = 0.8912509381337456;
	double by = value < 0x4C ? 4096 : 0;
	for (int i = 0; i < value && by > 0; i++) by *= step;
	sound(m, mcuNow(m));
	m->gain[command == 0x15] = (int) (by + 0.5);
}
static void mcuOut(unsigned port, uint8_t v) {
	struct Ns10Mp3* const m = board;
	if (port == TMP95_PA) m->pa = v;
	if (port != TMP95_P7) return;
	m->p7 = v;
	bool const clock = v & 4;
	if (clock && !m->clocked && !(v & 8)) {
		m->shift |= (uint8_t) ((v >> 1 & 1) << m->bits);
		if (++m->bits == 8) {
			if (m->second) decoderTold(m, m->command, m->shift);
			else m->command = m->shift;
			m->second = !m->second;
			m->bits = m->shift = 0;
		}
	}
	m->clocked = clock;
}
static uint16_t mcuAnalog(unsigned channel) {
	return channel < 2 ? board->analog[channel] : 0;
}

static void mcuTo(struct Ns10Mp3* m, int64_t now) {
	if (!m->runs || now <= m->at) return;
	board = m;
	tmp95Run(&m->mcu, &m->bus, (now - m->at) * 220 / 147);
}

// --- what the main CPU sees

uint16_t ns10Mp3Read(struct Ns10Mp3* m, int64_t now, uint32_t a) {
	mcuTo(m, now);
	if (a >= 0x1F320000) {
		const uint8_t* const at = m->ram + (m->bank * BANK_SIZE + (a & (BANK_SIZE - 2))) % MCU_RAM;
		return (uint16_t) (at[0] | at[1] << 8);
	}
	switch (a & 0x1FFFE) {
	case 0x6: return !m->busy;
	case 0xE: return 1;
	default: return 0;
	}
}
void ns10Mp3Write(struct Ns10Mp3* m, int64_t now, uint32_t a, uint16_t v, uint16_t mask) {
	mcuTo(m, now);
	if (a >= 0x1F320000) {
		uint8_t* const at = m->ram + (m->bank * BANK_SIZE + (a & (BANK_SIZE - 2))) % MCU_RAM;
		if (mask & 0xFF) at[0] = (uint8_t) v;
		if (mask & 0xFF00) at[1] = (uint8_t) (v >> 8);
		return;
	}
	switch (a & 0x1FFFE) {
	case 0x0:
		if (v != 1) break;
		board = m;
		m->runs = true;
		m->at = now;
		tmp95Power(&m->mcu, &m->bus);
		break;
	case 0x6:
		m->busy = true;
		if (m->runs) tmp95Ask(&m->mcu, TMP95_INT5);
		break;
	case 0xC: m->bank = v & 63; break;
	}
}

void ns10Mp3Aim(struct Ns10Mp3* m, uint16_t x, uint16_t y) {
	m->analog[0] = y, m->analog[1] = x;
}
void ns10Mp3Audio(struct Ns10Mp3* m, int64_t now, int16_t* samples, int n) {
	mcuTo(m, now);
	sound(m, now);
	// (it keeps no more than a few samples behind the SPU's)
	if (m->made - m->taken > (uint32_t) n + 64) m->taken = m->made - (uint32_t) n;
	for (int i = 0; i < n * 2 && m->taken != m->made; i += 2) {
		const int16_t* const s = m->ring[m->taken++ & (RING - 1)];
		for (int k = 0; k < 2; k++) {
			int const v = samples[i + k] + s[k];
			samples[i + k] = (int16_t) (v > 32767 ? 32767 : v < -32768 ? -32768 : v);
		}
	}
}

struct Ns10Mp3* ns10Mp3Create(bool log) {
	struct Ns10Mp3* const m = calloc(1, sizeof *m);
	if (!m) return NULL;
	m->ram = calloc(1, MCU_RAM);
	if (!m->ram) {
		free(m);
		return NULL;
	}
	m->log = log;
	m->bus = (struct Tmp95Bus) { .analog = mcuAnalog, .memory = mcuMemory, .read = mcuRead, .write = mcuWrite, .in = mcuIn, .out = mcuOut, .vectors = 0xFFFF00, .wide = true };
	return m;
}
void ns10Mp3Free(struct Ns10Mp3* m) {
	if (m) free(m->ram);
	free(m);
}
void ns10Mp3Reset(struct Ns10Mp3* m, int64_t now) {
	uint16_t const x = m->analog[1], y = m->analog[0];
	memset(m->ram, 0, MCU_RAM);
	memset(&m->mcu, 0, sizeof *m - offsetof(struct Ns10Mp3, mcu));
	m->latches[1] = 0xFFFF;
	m->at = m->madeTo = now;
	ns10Mp3Aim(m, x, y);
	restart(m);
}
void ns10Mp3State(struct Ns10Mp3* m, struct SaveState* s, int64_t now) {
	stateBytes(s, m->ram, MCU_RAM);
	// (without the decoder's working memory: pointers are in it, and nothing it needs for the next frame)
	stateBytes(s, &m->mcu, offsetof(struct Ns10Mp3, decoder.scratch) - offsetof(struct Ns10Mp3, mcu));
	stateBytes(s, m->input, sizeof *m - offsetof(struct Ns10Mp3, input));
	if (!s->load || !s->data) return;
	STATE_BOOLS(&m->runs, &m->busy, &m->streams, &m->fed, &m->clocked, &m->second, &m->stuck);
	m->bank &= 63;
	m->bits &= 7;
	m->at = stateClamp(m->at, 0, now);
	int64_t const clock = (now - m->at) * 220 / 147;
	if (m->runs) m->mcu.clock = stateClamp(m->mcu.clock, clock - CPU_HZ, clock + 4096);
	board = m;
	tmp95Loaded(&m->mcu, &m->bus);
	m->madeTo = stateClamp(m->madeTo, now > CPU_HZ ? now - CPU_HZ : 0, now + 65536);
	m->held = m->held < 0 ? 0 : m->held > INPUT ? INPUT : m->held;
	// (the decoder's own counts, which pick from its buffers; it starts over when they can't be)
	if (m->decoder.reserv < 0 || m->decoder.reserv > (int) sizeof m->decoder.reserv_buf || m->decoder.free_format_bytes < 0 || m->decoder.free_format_bytes > INPUT) restart(m);
	if (m->pcmFrames && (m->channels < 1 || m->channels > 2 || m->pcmFrames < 0 || m->pcmFrames > 1152 || m->pcmAt >= (uint32_t) m->pcmFrames || m->rate < 8000 || m->rate > 48000)) {
		m->pcmFrames = 0;
		m->pcmAt = 0;
		m->channels = 2;
		m->rate = 44100;
	}
	if (m->phase >= 44100) m->phase = 0;
	for (int k = 0; k < 2; k++) if (m->gain[k] < 0 || m->gain[k] > 4096) m->gain[k] = 0;
	if (m->made - m->taken > RING) m->taken = m->made;
}

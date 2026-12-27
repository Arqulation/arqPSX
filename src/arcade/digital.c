/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/digital.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "arcade/cartridge.h"
#include "audio/dr_mp3.h"
#include "psx.h"

// What the board does was read from MAME's notes on it.

enum { MUSIC_SIZE = 0x2000000, SAMPLE = 768 };  // (768 CPU cycles to a sample at 44100 Hz)
enum { INPUT = 0xE00, RING = 8192 };
enum { CTRL_DECODE = 0x2000, CTRL_STREAM = 0x4000, CTRL_COUNT = 0x8000 };
enum { STATE_WANTS = 0x1000, STATE_IDLE = 0x2000, STATE_PLAYING = 0x4000 };

// The decoder's control bus, two-wired: its address, then what is written or read
enum { BUS_IDLE, BUS_ADDRESS, BUS_WHAT, BUS_WRITE, BUS_READ, BUS_IGNORE };
struct Bus {
	bool scl, sda, out;
	uint8_t phase, bit, shift;
	uint32_t count;
	uint8_t bytes[6];  // a write's first ones
	uint32_t value;    // the word being written, or the frames decoded, being read
};

struct Digital {
	uint8_t* ram;
	uint32_t writeAt, readAt;
	uint32_t start, end, at;         // of the music in RAM
	uint16_t key1, key2, now1, now2; // the keys, as set and as they've gone on
	uint8_t key3, now3;
	bool simple;                     // the first board's scrambling, one key
	uint16_t control, frames;
	bool synced;                     // a frame has come since the counter was set
	int64_t counterAt;               // when the counter was 0
	uint32_t counterRead;
	struct Ds2401 id;
	struct Bus bus;
	uint8_t output[8];

	drmp3dec decoder;
	uint8_t input[INPUT];
	int held;                        // bytes in it
	bool stuck;                      // nothing to be decoded until more comes
	int16_t pcm[DRMP3_MAX_SAMPLES_PER_FRAME];
	int pcmFrames, channels, rate;
	uint32_t pcmAt, phase;           // the sample it's at, and the way to the next at another rate
	uint32_t decoded;
	bool playing, muted;
	int gain[2];                     // 4096: as it is
	int64_t madeTo;                  // the cycle its sound is made up to
	int16_t ring[RING][2];
	uint32_t made, taken;
};

static void restart(struct Digital* d) {
	drmp3dec_init(&d->decoder);
	d->held = 0;
	d->stuck = false;
	d->pcmFrames = 0;
	d->pcmAt = d->phase = 0;
	d->decoded = 0;
}

static void clearCounter(struct Digital* d, int64_t now) {
	d->synced = false;
	d->counterAt = now;
	d->counterRead = 0;
}

static uint32_t counter(const struct Digital* d, int64_t now) {
	return d->synced || d->simple ? (uint32_t) ((now - d->counterAt) / SAMPLE) : 0;
}

// The music starts over with new places or keys
static void rewound(struct Digital* d, int64_t now) {
	d->at = d->start;
	d->now1 = d->key1;
	d->now2 = d->key2;
	d->now3 = d->simple ? 0 : d->key3;
	d->frames = 0;
	clearCounter(d, now);
	restart(d);
}

// Trades places between the pairs of bits (1 and 0, 3 and 2...) whose odd bit is set in the key, and
// turns over the even bits set in it
static uint16_t mix(uint16_t v, uint16_t key) {
	uint16_t const pairs = (uint16_t) ((v ^ v >> 1) & key >> 1 & 0x5555);
	return (uint16_t) (v ^ pairs ^ pairs << 1 ^ (key & 0x5555));
}
static uint16_t swapBits(uint16_t v, int low) {
	uint16_t const x = (uint16_t) ((v >> low ^ v >> (low + 1)) & 1);
	return (uint16_t) (v ^ x << low ^ x << (low + 1));
}

static uint16_t unscramble(struct Digital* d, uint16_t v) {
	if (d->simple) {
		v = mix(v, d->now1);
		d->now1 = (uint16_t) (d->now1 << 1 | d->now1 >> 15);
		return v;
	}
	v = mix(v, swapBits(swapBits(swapBits(d->now1 ^ d->now2, 13), 7), 1));
	// (the third key's bits, going down the odd ones and up the even)
	for (int i = 0; i < 8; i++) v ^= (uint16_t) ((d->now3 >> (7 - i) & 1) << (15 - 2 * i) | (d->now3 >> i & 1) << (14 - 2 * i));
	if ((d->now1 >> 14 ^ d->now1 >> 15) & 1) d->now2 = (uint16_t) (d->now2 << 1 | d->now2 >> 15);
	d->now1 = (uint16_t) ((d->now1 & 0x8000) | (d->now1 << 1 & 0x7FFE) | (d->now1 >> 14 & 1));
	d->now3++;
	return v;
}

static bool streaming(const struct Digital* d) {
	return (d->control & CTRL_STREAM) && d->at >= d->start && d->at < d->end;
}

static void feed(struct Digital* d) {
	if (!(d->control & CTRL_DECODE)) return;
	while (d->held + 2 <= INPUT && streaming(d)) {
		uint32_t const a = d->at & (MUSIC_SIZE - 2);
		uint16_t const v = unscramble(d, (uint16_t) (d->ram[a] | d->ram[a + 1] << 8));
		d->input[d->held++] = (uint8_t) (v >> 8);
		d->input[d->held++] = (uint8_t) v;
		d->at += 2;
		d->stuck = false;
	}
}

// The next frame of music, when there is one
static bool decode(struct Digital* d, int64_t at) {
	d->pcmFrames = 0;
	d->pcmAt = 0;
	for (int tries = 0; tries < 16; tries++) {
		feed(d);
		if (d->stuck || !d->held) break;
		drmp3dec_frame_info info;
		memset(&info, 0, sizeof info);
		int const n = drmp3dec_decode_frame(&d->decoder, d->input, d->held, d->pcm, &info);
		int used = info.frame_bytes;
		if (used > d->held) used = d->held;
		if (!used) {
			if (d->held < INPUT - 1) {
				d->stuck = true;
				break;
			}
			used = 1;
		}
		d->held -= used;
		memmove(d->input, d->input + used, (size_t) d->held);
		if (n > 0) {
			d->pcmFrames = n;
			d->channels = info.channels;
			d->rate = info.sample_rate ? info.sample_rate : 44100;
			d->decoded++;
			if (!d->synced) {
				clearCounter(d, at);
				d->synced = true;
			}
			if (d->control & CTRL_COUNT) d->frames++;
			d->playing = true;
			feed(d);
			return true;
		}
	}
	d->playing = false;
	return false;
}

// Makes the sound up to now, so that what the game reads of it is right to the sample
static void run(struct Digital* d, int64_t now) {
	while (d->madeTo + SAMPLE <= now) {
		d->madeTo += SAMPLE;
		int l = 0, r = 0;
		if (d->pcmFrames || decode(d, d->madeTo)) {
			const int16_t* s = d->pcm + d->pcmAt * (uint32_t) d->channels;
			if (!d->muted) {
				l = s[0] * d->gain[0] >> 12;
				r = s[d->channels - 1] * d->gain[1] >> 12;
			}
			d->phase += (uint32_t) d->rate;
			while (d->phase >= 44100) {
				d->phase -= 44100;
				d->pcmAt++;
			}
			if (d->pcmAt >= (uint32_t) d->pcmFrames) d->pcmFrames = 0;
		}
		int16_t* o = d->ring[d->made++ & (RING - 1)];
		o[0] = (int16_t) (l > 32767 ? 32767 : l < -32768 ? -32768 : l);
		o[1] = (int16_t) (r > 32767 ? 32767 : r < -32768 ? -32768 : r);
		if (d->made - d->taken > RING) d->taken = d->made - RING;
	}
}

void digitalAudio(struct Digital* d, int64_t now, int16_t* samples, int n) {
	run(d, now);
	// (it keeps no more than a few samples behind the SPU's)
	if (d->made - d->taken > (uint32_t) n + 64) d->taken = d->made - (uint32_t) n;
	for (int i = 0; i < n * 2 && d->taken != d->made; i += 2) {
		const int16_t* s = d->ring[d->taken++ & (RING - 1)];
		for (int k = 0; k < 2; k++) {
			int const v = samples[i + k] + s[k];
			samples[i + k] = (int16_t) (v > 32767 ? 32767 : v < -32768 ? -32768 : v);
		}
	}
}

// --- the control bus

// A byte written after the write command: the first 4 bits are the operation
static void busByte(struct Digital* d, uint8_t v) {
	struct Bus* b = &d->bus;
	uint32_t const n = b->count++;
	if (n < 6) b->bytes[n] = v;
	int const operation = b->bytes[0] >> 4;
	if (operation == 9 && n == 3) {  // a register: 8 bits of address, 20 of value
		int const reg = (b->bytes[0] & 15) << 4 | b->bytes[1] >> 4;
		uint32_t const value = (b->bytes[1] & 15u) | (uint32_t) b->bytes[2] << 12 | (uint32_t) v << 4;
		if (reg == 0xAA) d->muted = value == 1;
	} else if ((operation == 10 || operation == 11) && n >= 6) {  // memory: a count, an address, then words
		uint32_t const word = (n - 6) / 4, part = (n - 6) & 3;
		if (word >= ((uint32_t) b->bytes[2] << 8 | b->bytes[3])) return;
		if (part == 0) b->value = (uint32_t) v << 8;
		else if (part == 1) b->value |= v;
		else if (part == 3) {
			b->value |= (v & 15u) << 16;
			uint32_t const at = ((uint32_t) b->bytes[4] << 8 | b->bytes[5]) + word;
			// (the volumes from left to left and right to right: 80000 is -1, twice what it takes as whole)
			if (operation == 11 && (at == 0x7F8 || at == 0x7FB)) {
				d->gain[at == 0x7FB] = b->value ? (int) ((0x100000 - b->value) >> 6) : 0;
			}
		}
	}
}

static void busWrite(struct Digital* d, bool scl, bool sda) {
	struct Bus* b = &d->bus;
	if (sda != b->sda && b->scl && scl) {
		b->phase = sda ? BUS_IDLE : BUS_ADDRESS;
		b->bit = 0;
		b->out = true;
	}
	b->sda = sda;
	if (scl == b->scl) return;
	b->scl = scl;
	if (b->phase == BUS_IDLE || b->phase == BUS_IGNORE) return;
	if (!scl) {
		// (its answers change while the clock is low: the acknowledgement, or a byte's bits)
		// (reading, only the address is the decoder's to acknowledge)
		if (b->phase == BUS_READ) b->out = b->bit < 8 ? b->shift >> (7 - b->bit) & 1 : b->count != 0;
		else b->out = b->bit != 8;
		return;
	}
	if (b->bit < 8) {
		if (b->phase != BUS_READ) b->shift = (uint8_t) (b->shift << 1 | sda);
		if (++b->bit < 8 || b->phase == BUS_READ) return;
		switch (b->phase) {
		case BUS_ADDRESS:
			if (b->shift == 0x3A) b->phase = BUS_WHAT;
			else if (b->shift == 0x3B) b->phase = BUS_READ;
			else b->phase = BUS_IGNORE;
			b->count = 0;
			break;
		case BUS_WHAT:
			b->phase = b->shift == 0x68 ? BUS_WRITE : BUS_IGNORE;
			if (b->shift == 0x69) {
				b->value = d->decoded;
				b->phase = BUS_WHAT;  // (what's read comes after another start)
			} else if (b->shift == 0x6A) {
				b->phase = BUS_WHAT;
			}
			b->count = 0;
			break;
		case BUS_WRITE: busByte(d, b->shift); break;
		}
		return;
	}
	b->bit = 0;  // the ninth clock
	if (b->phase == BUS_READ) {
		static const uint8_t order[4] = { 8, 0, 24, 16 };
		if (b->count && sda) b->phase = BUS_IGNORE;
		else b->shift = (uint8_t) (b->value >> order[b->count++ & 3]);
	}
}

// --- the registers

static uint32_t half(uint32_t whole, bool high, uint16_t v) {
	return high ? (whole & 0xFFFF) | (uint32_t) v << 16 : (whole & 0xFFFF0000) | v;
}

uint16_t digitalRead(struct Digital* d, int64_t now, uint32_t a) {
	run(d, now);
	switch (a) {
	case 0x02: return 1;
	case 0x80: return 0x1234;
	case 0xA0: return (uint16_t) (d->start >> 16);
	case 0xA2: return (uint16_t) d->start;
	case 0xA4: return (uint16_t) (d->end >> 16);
	case 0xA6: return (uint16_t) d->end;
	case 0xA8: return d->frames;
	case 0xAA: return STATE_WANTS | (d->playing ? STATE_PLAYING : STATE_IDLE);
	case 0xAC: return (uint16_t) ((d->bus.scl ? 0x2000 : 0) | (d->bus.sda && d->bus.out ? 0x1000 : 0));
	case 0xAE: return streaming(d) ? 0x1000 : 0;
	case 0xB4: {
		uint16_t const v = (uint16_t) (d->ram[d->readAt] | d->ram[d->readAt + 1] << 8);
		d->readAt = (d->readAt + 2) & (MUSIC_SIZE - 2);
		return v;
	}
	case 0xCA: return (uint16_t) (d->counterRead >> 16);
	case 0xCC:
		d->counterRead = counter(d, now);
		return (uint16_t) d->counterRead;
	case 0xCE: return (uint16_t) (counter(d, now) - d->counterRead);
	case 0xEE: return ds2401Read(&d->id, now) ? 0x1000 : 0;
	case 0xF6: return 0xB000;  // the gate array: loaded and well
	}
	return 0;
}

void digitalWrite(struct Digital* d, int64_t now, uint32_t a, uint16_t v) {
	run(d, now);
	switch (a) {
	case 0xA0: case 0xA2:
		d->start = half(d->start, a == 0xA0, v);
		rewound(d, now);
		break;
	case 0xA4: case 0xA6:
		d->end = half(d->end, a == 0xA4, v);
		rewound(d, now);
		break;
	case 0xA8:
		d->key1 = v;
		rewound(d, now);
		break;
	case 0xEA:
		d->key2 = v;
		rewound(d, now);
		break;
	case 0xEC:
		d->key3 = (uint8_t) v;
		rewound(d, now);
		break;
	case 0xAC: busWrite(d, v & 0x2000, v & 0x1000); break;
	case 0xAE:
		if (!(v & CTRL_COUNT)) d->frames = 0;
		if ((v ^ d->control) & (CTRL_DECODE | CTRL_STREAM)) restart(d);
		d->control = v;
		break;
	case 0xB0: case 0xB2: d->writeAt = half(d->writeAt, a == 0xB0, v) & (MUSIC_SIZE - 2); break;
	case 0xB4:
		d->ram[d->writeAt] = (uint8_t) v;
		d->ram[d->writeAt + 1] = (uint8_t) (v >> 8);
		d->writeAt = (d->writeAt + 2) & (MUSIC_SIZE - 2);
		break;
	case 0xB6: case 0xB8: d->readAt = half(d->readAt, a == 0xB6, v) & (MUSIC_SIZE - 2); break;
	case 0xCC: clearCounter(d, now); break;
	case 0xE0: d->output[1] = (uint8_t) (v >> 12); break;
	case 0xE2: d->output[0] = (uint8_t) (v >> 12); break;
	case 0xE4: d->output[3] = (uint8_t) (v >> 12); break;
	case 0xE6: d->output[7] = (uint8_t) (v >> 12); break;
	case 0xEE: ds2401Write(&d->id, now, !(v & 0x1000)); break;
	case 0xFA: d->output[4] = (uint8_t) (v >> 12); break;
	case 0xFC: d->output[5] = (uint8_t) (v >> 12); break;
	case 0xFE: d->output[2] = (uint8_t) (v >> 12); break;
	}
}

int digitalOutput(const struct Digital* d, int n) {
	return d->output[n & 7];
}

// All of it, its 32 MB too
void digitalState(struct Digital* d, struct SaveState* s, int64_t now) {
	bool const simple = d->simple;
	stateBytes(s, d->ram, MUSIC_SIZE);
	// (without the decoder's working memory: pointers are in it, and nothing it needs for the next frame)
	stateBytes(s, &d->writeAt, offsetof(struct Digital, decoder.scratch) - offsetof(struct Digital, writeAt));
	stateBytes(s, d->input, sizeof *d - offsetof(struct Digital, input));
	if (!s->load || !s->data) return;
	d->simple = simple;
	STATE_BOOLS(&d->synced, &d->stuck, &d->playing, &d->muted, &d->bus.scl, &d->bus.sda, &d->bus.out);
	d->writeAt &= MUSIC_SIZE - 2;
	d->readAt &= MUSIC_SIZE - 2;
	d->counterAt = stateClamp(d->counterAt, 0, now);
	d->madeTo = stateClamp(d->madeTo, now > CPU_HZ ? now - CPU_HZ : 0, now);
	ds2401Loaded(&d->id, now);
	if (d->bus.bit > 8) d->bus.bit = 0;
	d->held = d->held < 0 ? 0 : d->held > INPUT ? INPUT : d->held;
	// (the decoder's own counts, which pick from its buffers; it starts over when they can't be)
	if (d->decoder.reserv < 0 || d->decoder.reserv > (int) sizeof d->decoder.reserv_buf || d->decoder.free_format_bytes < 0 ||
		d->decoder.free_format_bytes > INPUT) restart(d);
	if (d->pcmFrames && (d->channels < 1 || d->channels > 2 || d->pcmFrames < 0 || d->pcmFrames > 1152 || d->pcmAt >= (uint32_t) d->pcmFrames || d->rate < 8000 || d->rate > 48000)) {
		d->pcmFrames = 0;
		d->pcmAt = 0;
		d->channels = 2;
		d->rate = 44100;
	}
	if (d->phase >= 44100) d->phase = 0;
	for (int k = 0; k < 2; k++) if (d->gain[k] < 0 || d->gain[k] > 16384) d->gain[k] = 4096;
	if (d->made - d->taken > RING) d->taken = d->made;
}

void digitalReset(struct Digital* d, int64_t now) {
	d->writeAt = d->readAt = d->start = d->end = d->at = 0;
	d->key1 = d->key2 = d->now1 = d->now2 = 0;
	d->key3 = d->now3 = 0;
	d->control = d->frames = 0;
	clearCounter(d, now);
	ds2401Reset(&d->id);
	memset(&d->bus, 0, sizeof d->bus);
	d->bus.scl = d->bus.sda = d->bus.out = true;
	memset(d->output, 0, sizeof d->output);
	restart(d);
	d->playing = d->muted = false;
	d->gain[0] = d->gain[1] = 4096;
	d->madeTo = now;
	d->made = d->taken = 0;
}

struct Digital* digitalCreate(const uint8_t id[8], bool simpleScramble) {
	struct Digital* d = calloc(1, sizeof *d);
	if (!d) return NULL;
	if (!(d->ram = calloc(1, MUSIC_SIZE))) {
		free(d);
		return NULL;
	}
	if (id) memcpy(d->id.id, id, 8);
	d->simple = simpleScramble;
	digitalReset(d, 0);
	return d;
}

void digitalFree(struct Digital* d) {
	if (!d) return;
	free(d->ram);
	free(d);
}

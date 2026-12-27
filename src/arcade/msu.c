/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/msu.h"

#include <ctype.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arcade/line.h"
#include "audio/dr_mp3.h"
#include "disc.h"
#include "md5.h"
#include "psx.h"

// Both ends send frames of a header of 2 bytes (the stations it has been through; then who sent it, in the
// top 3 bits, and a bit for each it's for: the unit is 0, the cabinets 1 to 4), up to 64 bytes of messages
// and a CRC, between C0s (SLIP: a C0 or DB inside is sent as two bytes). Most messages go in a stream inside
// them that is numbered and acknowledged, both ways.
enum { STATION = 1 };                   // the one cabinet's number
enum { SECTOR = 2048, INPUT = 0xE00, RING = 8192, WORDS = 32 };
enum { SAMPLE = 768 };                  // CPU cycles to a sample at 44100 Hz
enum { TICK = CPU_HZ / 1000 };          // the unit's clock
enum { BYTE_TIME = CPU_HZ / 11520 };    // 115200 baud, 10 bits to a byte
enum { SILENCE = 10000 };               // ticks until a cabinet that says nothing is forgotten
enum { AGAIN = 400 };                   // ticks until what wasn't acknowledged is sent again
enum { HEARD = 160, STREAM = 512, CHUNK = 56 };

struct Msu {
	bool standIn;  // its disc is another version's
	struct Disc* disc;
	char phrase[52];                     // that its tracks' keys are made from, from its program
	uint32_t root, rootSize;

	// The line
	struct Line line;
	uint8_t heard[HEARD];                // the frame coming from the game
	uint16_t heardSize;
	bool escaped;

	// The session
	bool joined;
	char name[33];
	uint8_t changes;                     // counts joinings
	int64_t heardAt;
	uint8_t next;                        // of the game's stream: the number of the byte that comes next
	uint8_t in[256];                     // what's come of it that isn't a whole message yet
	uint16_t inSize;
	uint8_t out[STREAM];                 // our stream, from the first byte not acknowledged
	uint16_t outSize, outSent;
	uint8_t outFirst;                    // that byte's number
	bool owes;                           // an acknowledgement
	int64_t sentOutAt;

	// The player
	bool open, playing, muted, brief;
	uint8_t volume;
	uint16_t every;                      // ticks between reports of where it is, 0 for none
	int64_t reportAt;
	uint32_t at, left;                   // the sector and bytes of the track not read yet
	uint16_t s[WORDS];                   // the unscrambling
	uint8_t step;
	uint16_t skip;                       // words at its start that are nothing
	drmp3dec decoder;
	uint8_t input[INPUT];
	int32_t held;
	int16_t pcm[DRMP3_MAX_SAMPLES_PER_FRAME];
	int32_t pcmFrames, pcmAt, channels;
	uint32_t played;
	int64_t madeTo;
	int16_t ring[RING][2];
	uint32_t made, taken;
};

// --- its disc: ISO 9660, all in one folder

static void sector(struct Msu* m, uint32_t lba, uint8_t to[SECTOR]) {
	uint8_t raw[2448];
	memset(raw, 0, sizeof raw);
	discReadRaw(m->disc, (int32_t) lba, raw);
	memcpy(to, raw + (raw[15] == 1 ? 16 : 24), SECTOR);
}
static uint32_t le32(const uint8_t* b) {
	return b[0] | (uint32_t) b[1] << 8 | (uint32_t) b[2] << 16 | (uint32_t) b[3] << 24;
}

static bool find(struct Msu* m, const char* name, uint32_t* at, uint32_t* size) {
	size_t const n = strlen(name);
	uint8_t b[SECTOR];
	for (uint32_t i = 0; n && i < m->rootSize / SECTOR && i < 256; i++) {
		sector(m, m->root + i, b);
		for (int o = 0; o + 33 < SECTOR && b[o] > 33 && o + b[o] <= SECTOR; o += b[o]) {
			size_t const length = b[o + 32];
			if (length < n || o + 33 + length > SECTOR || (length > n && b[o + 33 + n] != ';')) continue;
			size_t k = 0;
			while (k < n && toupper(b[o + 33 + k]) == toupper((unsigned char) name[k])) k++;
			if (k < n) continue;
			*at = le32(b + o + 2);
			*size = le32(b + o + 10);
			return true;
		}
	}
	return false;
}

// The phrase stands in the unit's program, the last text before the name of its next source file
static bool learn(struct Msu* m) {
	static const char mark[] = "\0mts.c";
	uint32_t at, size;
	uint8_t b[SECTOR];
	sector(m, 16, b);
	if (memcmp(b + 1, "CD001", 5)) return false;
	m->root = le32(b + 158);
	m->rootSize = le32(b + 166);
	if (!find(m, "GXA25PWB.EBF", &at, &size) || size > 0x100000) return false;
	uint32_t const sectors = (size + SECTOR - 1) / SECTOR;
	uint8_t* const program = malloc((size_t) sectors * SECTOR);
	if (!program) return false;
	for (uint32_t i = 0; i < sectors; i++) sector(m, at + i, program + i * SECTOR);
	bool good = false;
	for (uint32_t i = 1; i + sizeof mark < size && !good; i++) {
		if (memcmp(program + i, mark, sizeof mark)) continue;
		uint32_t end = i;
		while (end && !program[end - 1]) end--;
		uint32_t start = end;
		while (start && program[start - 1]) start--;
		if (end - start < 16 || end - start >= sizeof m->phrase) break;
		memset(m->phrase, 0, sizeof m->phrase);
		memcpy(m->phrase, program + start, end - start);
		good = true;
	}
	free(program);
	return good;
}

// --- a track

// A track's key: the phrase with the track's name written over a part of it, through MD5, spread over 32
// words the way RC5 does it
static void keyFrom(struct Msu* m, const char* name, size_t n) {
	char text[sizeof m->phrase + 1];
	memcpy(text, m->phrase, sizeof m->phrase);
	text[sizeof m->phrase] = 0;
	for (size_t i = 0; i < n && n + i < sizeof m->phrase - 1; i++) text[n + i] = (char) tolower((unsigned char) name[i]);
	struct ArqMd5 md5;
	uint8_t sum[16];
	arqMd5Start(&md5);
	arqMd5Update(&md5, (const uint8_t*) text, strlen(text));
	arqMd5Finish(&md5, sum);
	uint16_t key[8];
	for (int i = 0; i < 8; i++) key[i] = (uint16_t) (sum[i * 2] << 8 | sum[i * 2 + 1]);
	for (int i = 0; i < WORDS; i++) m->s[i] = (uint16_t) (0xB7E1 + i * 0x9E37);
	uint16_t a = 0, b = 0;
	uint8_t total = 0;
	for (int i = 0; i < WORDS; i++) {
		uint16_t s = m->s[i], k = key[i & 7];
		for (int turn = 0; turn < 3; turn++) {
			uint16_t v = (uint16_t) (s + a + b);
			a = s = (uint16_t) (v >> 3 | v << 13);
			v = (uint16_t) (k + a + b);
			int const by = v & 15;
			b = k = (uint16_t) (v << by | v >> (16 - by));
		}
		m->s[i] = s;
		key[i & 7] = k;
		total = (uint8_t) (total + s);
	}
	m->skip = 0x43 + total % 0xBD;
	m->step = (uint8_t) m->skip;
}

static uint16_t unscramble(struct Msu* m, uint16_t v) {
	uint8_t const i = m->step++;
	uint16_t* const s = m->s;
	uint16_t const t0 = s[(i + 3) & 31], t1 = s[(i + 2) & 31];
	int const by = ((t0 + t1) & 7) + 4;
	v = (uint16_t) (v - t0);
	v = (uint16_t) (v << (16 - by) | v >> by) ^ t1;
	v = (uint16_t) (v - (s[i & 31] ^ s[(i + 1) & 31]));
	s[i & 31] = (uint16_t) (s[i & 31] + s[(i + 1) & 31]);
	return v;
}

static void stop(struct Msu* m) {
	m->open = m->playing = false;
	m->held = m->pcmFrames = m->pcmAt = 0;
	m->left = 0;
}

static bool openTrack(struct Msu* m, const char* path) {
	stop(m);
	const char* name = path;
	for (const char* c = path; *c; c++) if (*c == '/' || *c == '\\' || *c == ':') name = c + 1;
	const char* dot = strchr(name, '.');
	uint32_t size;
	char japan[16];
	if (!find(m, name, &m->at, &size)) {
		// (a disc that stands in for another version's has that one's files under its own region's letter, the first)
		if (!m->standIn || strlen(name) >= sizeof japan) return false;
		snprintf(japan, sizeof japan, "J%s", name + 1);
		if (!find(m, japan, &m->at, &size)) return false;
		dot = dot ? japan + (dot - name) : NULL;
		name = japan;
	}
	keyFrom(m, name, dot ? (size_t) (dot - name) : strlen(name));
	m->left = size & ~1u;
	m->played = 0;
	drmp3dec_init(&m->decoder);
	m->open = true;
	return true;
}

// Reads on when there's room for a sector
static void feed(struct Msu* m) {
	while (m->left && m->held + SECTOR <= INPUT) {
		uint8_t b[SECTOR];
		sector(m, m->at++, b);
		uint32_t const n = m->left < SECTOR ? m->left : SECTOR;
		m->left -= n;
		for (uint32_t i = 0; i < n; i += 2) {
			uint16_t const v = unscramble(m, (uint16_t) (b[i] << 8 | b[i + 1]));
			if (m->skip) {
				m->skip--;
				continue;
			}
			m->input[m->held++] = (uint8_t) (v >> 8);
			m->input[m->held++] = (uint8_t) v;
		}
	}
}

static bool decode(struct Msu* m) {
	m->pcmFrames = m->pcmAt = 0;
	for (int tries = 0; tries < 64; tries++) {
		feed(m);
		if (!m->held) return false;
		drmp3dec_frame_info info;
		memset(&info, 0, sizeof info);
		int const n = drmp3dec_decode_frame(&m->decoder, m->input, m->held, m->pcm, &info);
		int used = info.frame_bytes;
		if (used <= 0 || used > m->held) used = m->left ? 1 : m->held;  // (what's left at the end is no frame)
		m->held -= used;
		memmove(m->input, m->input + used, (size_t) m->held);
		if (n > 0 && info.channels > 0) {
			m->pcmFrames = n;
			m->channels = info.channels;
			return true;
		}
	}
	return false;
}

static void say(struct Msu* m, const uint8_t* bytes, int n);

// Makes the sound up to now
static void play(struct Msu* m, int64_t now) {
	while (m->madeTo + SAMPLE <= now) {
		m->madeTo += SAMPLE;
		int l = 0, r = 0;
		if (m->playing) {
			if (m->pcmFrames || decode(m)) {
				const int16_t* s = m->pcm + m->pcmAt * m->channels;
				if (!m->muted) {
					l = s[0] * m->volume / 127;
					r = s[m->channels - 1] * m->volume / 127;
				}
				m->played++;
				if (++m->pcmAt >= m->pcmFrames) m->pcmFrames = 0;
			} else {
				static const uint8_t over[2] = { 0x47, 1 };
				stop(m);
				say(m, over, 2);
			}
		}
		int16_t* const o = m->ring[m->made++ & (RING - 1)];
		o[0] = (int16_t) l;
		o[1] = (int16_t) r;
	}
	if (m->made - m->taken > RING) m->taken = m->made - RING;
}

void msuAudio(struct Msu* m, int64_t now, int16_t* samples, int n) {
	play(m, now);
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

// --- frames

static uint16_t crc(const uint8_t* b, int n) {
	uint16_t c = 0xFFFF;
	for (int i = 0; i < n; i++) {
		c ^= b[i];
		for (int k = 0; k < 8; k++) c = c & 1 ? (uint16_t) (c >> 1 ^ 0x8408) : (uint16_t) (c >> 1);
	}
	return c;
}

static void frame(struct Psx* p, struct Msu* m, const uint8_t* bytes, int n) {
	uint8_t f[80];
	if (n > 64 || lineWaiting(&m->line) + 2u * (unsigned) n + 16 > LINE) return;
	f[0] = 0;
	f[1] = 1 << STATION;
	memcpy(f + 2, bytes, (size_t) n);
	n += 2;
	uint16_t const c = (uint16_t) ~crc(f, n);
	f[n++] = (uint8_t) c;
	f[n++] = (uint8_t) (c >> 8);
	linePut(p, &m->line, 0xC0);
	for (int i = 0; i < n; i++) {
		if (f[i] == 0xC0 || f[i] == 0xDB) {
			linePut(p, &m->line, 0xDB);
			linePut(p, &m->line, f[i] == 0xC0 ? 0xDC : 0xDD);
		} else linePut(p, &m->line, f[i]);
	}
	linePut(p, &m->line, 0xC0);
}

static void say(struct Msu* m, const uint8_t* bytes, int n) {
	if (m->outSize + n > STREAM) return;
	memcpy(m->out + m->outSize, bytes, (size_t) n);
	m->outSize = (uint16_t) (m->outSize + n);
}

// Sends what the stream has that's new, or just the acknowledgement
static void flow(struct Psx* p, struct Msu* m, int64_t now) {
	if (!m->joined) return;
	if (m->outSent && now - m->sentOutAt > (int64_t) AGAIN * TICK) m->outSent = 0;
	while (m->owes || (m->outSent < m->outSize && m->outSent < 64)) {
		int n = m->outSize - m->outSent;
		if (n > CHUNK) n = CHUNK;
		if (n > 64 - m->outSent) n = 64 - m->outSent;
		uint8_t b[4 + CHUNK] = { 0xFF, (uint8_t) (m->outFirst + m->outSent), m->next, (uint8_t) n };
		memcpy(b + 4, m->out + m->outSent, (size_t) n);
		frame(p, m, b, 4 + n);
		m->outSent = (uint16_t) (m->outSent + n);
		m->owes = false;
		if (n) m->sentOutAt = now;
	}
}

static void leave(struct Msu* m) {
	stop(m);
	m->joined = m->muted = false;
	m->every = 0;
	m->volume = 127;
	m->next = m->outFirst = 0;
	m->inSize = m->outSize = m->outSent = 0;
	m->owes = false;
}

// How long the message at b is, 0 for one that isn't all there
static int lengthOf(const uint8_t* b, int n) {
	int want = 1;
	switch (b[0]) {
	case 0x04: want = 3; break;
	case 0x06: case 0x40: want = n > 1 ? 2 + b[1] : 2; break;
	case 0x1C: case 0x44: case 0x48: case 0x4A: case 0x4C: case 0x58: case 0x60: case 0x62: want = 2; break;
	case 0x50: want = 4; break;
	}
	return want <= n && (n > 1 || want == 1) ? want : 0;
}

static void order(struct Psx* p, struct Msu* m, const uint8_t* b, int n, bool stream) {
	uint8_t reply[64] = { (uint8_t) (b[0] + 1), 1 };
	int size = 2;
	switch (b[0]) {
	case 0x04: {  // whose name
		int const length = b[2] > 32 ? 32 : b[2];
		reply[1] = (uint8_t) length;
		if (!b[1]) memcpy(reply + 2, "SESSION", 7);
		else if (b[1] == STATION) memcpy(reply + 2, m->name, 32);
		size = 2 + length;
		break;
	}
	case 0x06:  // an echo
		if (n > 62) return;
		memcpy(reply + 1, b + 1, (size_t) n - 1);
		size = n;
		break;
	case 0x1E: size = 1; break;
	case 0x20:  // what's wrong with it: nothing
		reply[1] = 4;
		size = 6;
		break;
	case 0x40: {
		char path[65] = "";
		int const length = b[1] > 64 ? 64 : b[1];
		memcpy(path, b + 2, (size_t) length);
		reply[1] = openTrack(m, path);
		break;
	}
	case 0x42:
		m->playing = m->open;
		reply[1] = m->open;
		m->madeTo = p->cycles - (p->cycles - m->madeTo) % SAMPLE;
		break;
	case 0x44: m->volume = b[1] & 127; break;
	case 0x4A: m->muted = b[1] & 1; break;
	case 0x48: case 0x4C:
		m->brief = b[0] == 0x4C;
		m->every = b[1] >> 2;
		m->reportAt = p->cycles + (int64_t) m->every * TICK;
		break;
	case 0x50: case 0x58: case 0x60: case 0x62: case 0x68: break;  // (the cabinets' sound in each other's, and its disc drive)
	default: return;
	}
	if (stream) say(m, reply, size);
	else frame(p, m, reply, size);
	// What its player does is only taken on by the reply: this says it's done (of a track played, at its end)
	static const uint8_t done[2] = { 0x47, 1 };
	if ((b[0] == 0x40 && reply[1]) || b[0] == 0x44 || b[0] == 0x4A) say(m, done, 2);
}

static void messages(struct Psx* p, struct Msu* m, const uint8_t* b, int n) {
	while (n > 0) {
		if (b[0] == 0x02) {  // a cabinet joins, with its name
			int const length = n - 2 < 32 ? n - 2 : 32;
			if (length < 0) return;
			if (!m->joined || memcmp(m->name, b + 2, (size_t) length)) {
				leave(m);
				memset(m->name, 0, sizeof m->name);
				memcpy(m->name, b + 2, (size_t) length);
				m->joined = true;
				if (!(++m->changes & 15)) m->changes++;
			}
			m->heardAt = p->cycles;
			uint8_t const welcome[2] = { 0x03, STATION };
			uint8_t const who[2] = { 0x01, (uint8_t) (m->changes << 4 | 1 << (STATION - 1)) };
			frame(p, m, welcome, 2);
			frame(p, m, who, 2);
			return;
		}
		if (b[0] == 0xFF) {  // the stream: number, acknowledgement, length
			if (n < 4 || n < 4 + b[3]) return;
			int const size = b[3];
			uint8_t const known = (uint8_t) (b[2] - m->outFirst);
			if (m->joined && known && known <= m->outSize && known <= 64) {
				memmove(m->out, m->out + known, (size_t) (m->outSize - known));
				m->outSize = (uint16_t) (m->outSize - known);
				m->outSent = m->outSent > known ? (uint16_t) (m->outSent - known) : 0;
				m->outFirst = b[2];
				m->sentOutAt = p->cycles;
			}
			if (m->joined && size) {
				uint8_t const old = (uint8_t) (m->next - b[1]);  // what of it came before
				if (old < size && m->inSize + size - old <= (int) sizeof m->in) {
					memcpy(m->in + m->inSize, b + 4 + old, (size_t) (size - old));
					m->inSize = (uint16_t) (m->inSize + size - old);
					m->next = (uint8_t) (m->next + size - old);
				}
				m->owes = true;
			}
			b += 4 + size;
			n -= 4 + size;
			continue;
		}
		int const length = lengthOf(b, n);
		if (!length) return;
		if (b[0]) order(p, m, b, length, false);
		b += length;
		n -= length;
	}
}

static void hear(struct Psx* p, struct Msu* m) {
	int const n = m->heardSize;
	// (the game's first frames come before it has a number)
	if (n < 5 || m->heard[0] & 0xF0 || !(m->heard[1] & 1) || crc(m->heard, n) != 0xF0B8) return;
	if (m->joined) m->heardAt = p->cycles;
	play(m, p->cycles);
	messages(p, m, m->heard + 2, n - 4);
	int at = 0, length;
	while (at < m->inSize && (length = lengthOf(m->in + at, m->inSize - at))) {
		order(p, m, m->in + at, length, true);
		at += length;
	}
	m->inSize = (uint16_t) (m->inSize - at);
	memmove(m->in, m->in + at, m->inSize);
	flow(p, m, p->cycles);
}

static void told(struct Psx* p, struct Msu* m, uint8_t v) {
	if (v == 0xC0) {
		if (m->heardSize && m->heardSize <= HEARD) hear(p, m);
		m->heardSize = 0;
		m->escaped = false;
		return;
	}
	if (v == 0xDB) {
		m->escaped = true;
		return;
	}
	if (m->escaped) v = v == 0xDC ? 0xC0 : v == 0xDD ? 0xDB : v;
	m->escaped = false;
	if (m->heardSize < HEARD) m->heard[m->heardSize++] = v;
	else m->heardSize = HEARD + 1;  // (too long to be one)
}

// --- the port

void msuRun(struct Psx* p, struct Msu* m) {
	int64_t const now = p->cycles;
	if (m->joined) {
		if (now - m->heardAt > (int64_t) SILENCE * TICK) leave(m);
		else {
			if (m->every && now >= m->reportAt) {
				m->reportAt += (int64_t) m->every * TICK;
				if (m->reportAt <= now) m->reportAt = now + (int64_t) m->every * TICK;
				play(m, now);
				uint32_t const at = m->played;
				uint8_t const brief[4] = { 0x4E, (uint8_t) at, (uint8_t) (at >> 8), (uint8_t) (at >> 16) };
				uint8_t const full[6] = { 0x46, 0, (uint8_t) at, (uint8_t) (at >> 8), (uint8_t) (at >> 16), (uint8_t) (at >> 24) };
				// (one that finds the line busy is left out: the next is as good)
				if (lineWaiting(&m->line) < 32) frame(p, m, m->brief ? brief : full, m->brief ? 4 : 6);
			}
			flow(p, m, now);
		}
	}
	lineRun(p, &m->line);
	if (m->joined) {
		if (m->every) psxSchedule(p, m->reportAt);
		if (m->outSent) psxSchedule(p, m->sentOutAt + (int64_t) AGAIN * TICK + 1);
	}
}

uint16_t msuLineRead(struct Psx* p, struct Msu* m, unsigned reg) {
	msuRun(p, m);
	return lineRead(p, &m->line, reg);
}

void msuLineWrite(struct Psx* p, struct Msu* m, unsigned reg, uint16_t v) {
	msuRun(p, m);
	if (!reg) told(p, m, (uint8_t) v);
	lineWrite(p, &m->line, reg, v);
	msuRun(p, m);
}

// --- the unit

void msuReset(struct Psx* p, struct Msu* m) {
	leave(m);
	lineReset(&m->line, BYTE_TIME);
	m->escaped = false;
	m->heardSize = 0;
	m->madeTo = p->cycles;
	m->made = m->taken = 0;
	m->channels = 2;
}

struct Msu* msuCreate(const char* disc, bool standIn) {
	struct Msu* const m = calloc(1, sizeof *m);
	if (!m) return NULL;
	if (!(m->disc = discOpen(disc)) || !learn(m)) {
		msuFree(m);
		return NULL;
	}
	m->standIn = standIn;
	m->volume = 127;
	m->channels = 2;
	return m;
}

void msuFree(struct Msu* m) {
	if (!m) return;
	if (m->disc) discClose(m->disc);
	free(m);
}

void msuState(struct Psx* p, struct Msu* m, struct SaveState* s) {
	// (without the decoder's working memory: pointers are in it, and nothing it needs for the next frame)
	stateBytes(s, &m->line, offsetof(struct Msu, decoder.scratch) - offsetof(struct Msu, line));
	stateBytes(s, m->input, sizeof *m - offsetof(struct Msu, input));
	if (!s->load || !s->data) return;
	int64_t const now = p->cycles;
	lineLoaded(p, &m->line, BYTE_TIME);
	STATE_BOOLS(&m->escaped, &m->joined, &m->owes, &m->open, &m->playing, &m->muted, &m->brief);
	m->heardAt = stateClamp(m->heardAt, 0, now);
	m->sentOutAt = stateClamp(m->sentOutAt, 0, now);
	m->reportAt = stateClamp(m->reportAt, 0, now + (int64_t) (m->every &= 63) * TICK);
	m->madeTo = stateClamp(m->madeTo, now > CPU_HZ ? now - CPU_HZ : 0, now);
	m->name[32] = 0;
	if (m->heardSize > HEARD + 1) m->heardSize = 0;
	if (m->inSize > sizeof m->in) m->inSize = 0;
	if (m->outSize > STREAM) m->outSize = 0;
	if (m->outSent > m->outSize) m->outSent = m->outSize;
	m->volume &= 127;
	if (m->left > 0x4000000) m->left = 0;
	m->left &= ~1u;
	if (m->held < 0 || m->held > INPUT) m->held = 0;
	m->held &= ~1;
	if (m->channels < 1 || m->channels > 2 || m->pcmFrames < 0 || m->pcmFrames > 1152 || m->pcmAt < 0 || (m->pcmFrames && m->pcmAt >= m->pcmFrames)) {
		m->channels = 2;
		m->pcmFrames = m->pcmAt = 0;
	}
	if (m->decoder.reserv < 0 || m->decoder.reserv > (int) sizeof m->decoder.reserv_buf || m->decoder.free_format_bytes < 0 ||
		m->decoder.free_format_bytes > INPUT) drmp3dec_init(&m->decoder);
	if (m->made - m->taken > RING) m->taken = m->made;
}

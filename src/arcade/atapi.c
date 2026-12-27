/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/atapi.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "psx.h"

// Written from the ATA/ATAPI-4 and MMC standards' command descriptions, with MAME read for what the games ask
// of it. The times are guesses at a 16x drive, not measured.

enum { ERR = 1, DRQ = 8, SEEK_DONE = 0x10, READY = 0x40, BUSY = 0x80 };
enum { REASON_COMMAND = 1, REASON_IN = 2 };
enum { TIME_COMMAND = 4000, TIME_SECTOR = 28224, TIME_SEEK = 200000 };
enum { KEEPS = 100 };  // sectors in the cache of a drive that has one
enum { NEXT_NONE, NEXT_PACKET, NEXT_EXECUTE, NEXT_DATA, NEXT_DONE };
enum { AUDIO_PLAYING = 0x11, AUDIO_PAUSED = 0x12, AUDIO_ENDED = 0x13, AUDIO_NONE = 0x15 };

static void be16(uint8_t* p, unsigned v) {
	p[0] = (uint8_t) (v >> 8);
	p[1] = (uint8_t) v;
}
static void be32(uint8_t* p, uint32_t v) {
	be16(p, v >> 16);
	be16(p + 2, v & 0xFFFF);
}
static uint32_t get16(const uint8_t* p) {
	return (uint32_t) p[0] << 8 | p[1];
}
static uint32_t get32(const uint8_t* p) {
	return get16(p) << 16 | get16(p + 2);
}
static void msf(uint8_t* p, int32_t lba) {
	lba += 150;
	p[0] = (uint8_t) (lba / 75 / 60);
	p[1] = (uint8_t) (lba / 75 % 60);
	p[2] = (uint8_t) (lba % 75);
}
static int32_t fromMsf(const uint8_t* p) {
	return (p[0] * 60 + p[1]) * 75 + p[2] - 150;
}

static void signature(struct Atapi* d) {
	d->reason = d->sector = 1;
	d->bytes = 0xEB14;
	d->head = 0;
}

void atapiReset(struct Atapi* d) {
	signature(d);
	d->status = 0;
	d->error = 1;
	d->feature = d->control = 0;
	d->irq = false;
	d->due = 0;
	d->next = NEXT_NONE;
	d->at = d->size = d->left = d->replyAt = 0;
	d->key = d->asc = d->ascq = 0;
	d->playing = d->paused = false;
	d->audioStatus = AUDIO_NONE;
}

// Where the firmware names the drive, and what it calls itself while taking new firmware
enum { NAME_AT = 0x3AB, NAME_SIZE = 28, FIRMWARE_HEADER = 32 };
static const char downloadName[NAME_SIZE + 1] = "MATSHITA CD98Q4 DOWNLOADGS0N";

void atapiInit(struct Atapi* d, struct Disc* disc) {
	memset(d, 0, sizeof *d);
	memcpy(d->firmware + NAME_AT, "MATSHITACD-ROM CR-589   GS0N", NAME_SIZE);  // (what the board's drives call themselves)
	d->disc = disc;
	d->sectorTime = TIME_SECTOR;
	d->unit = 2048;
	d->audioHeld = -1;
	if (disc) discToc(disc, &d->toc);
	atapiReset(d);
}

static uint32_t get24(const uint8_t* b) {
	return (uint32_t) b[0] << 16 | (uint32_t) b[1] << 8 | b[2];
}

void atapiDisc(struct Atapi* d, struct Disc* disc) {
	d->disc = disc;
	memset(&d->toc, 0, sizeof d->toc);
	if (disc) discToc(disc, &d->toc);
	d->audioHeld = -1;
	d->playing = d->paused = false;
	d->audioStatus = AUDIO_NONE;
	d->swapped = disc;
	if (d->packet[0] == 0x28 || d->packet[0] == 0xA8 || d->packet[0] == 0xBE) d->left = 0;  // (a read under way ends)
}

static void later(struct Atapi* d, int64_t now, int next, int64_t time) {
	d->status = (uint8_t) ((d->status | BUSY) & ~DRQ);
	d->next = (uint8_t) next;
	d->due = now + time;
}

static bool fail(struct Atapi* d, int key, int asc) {
	d->key = (uint8_t) key;
	d->asc = (uint8_t) asc;
	d->ascq = 0;
	return false;
}

// The track (1 up) a sector is in
static int trackAt(const struct Atapi* d, int32_t lba) {
	int t = d->toc.first_track;
	for (int i = d->toc.first_track; i <= d->toc.last_track; i++) if (d->toc.tracks[i].valid && (int32_t) d->toc.tracks[i].lba <= lba) t = i;
	return t;
}
static bool isData(const struct Atapi* d, int track) {
	return d->toc.tracks[track].control & 4;
}

static bool play(struct Atapi* d, int32_t from, int32_t to) {
	if (from < 0) from = 0;
	if (isData(d, trackAt(d, from))) return fail(d, 5, 0x64);
	d->audioAt = from;
	d->audioEnd = to;
	d->audioSample = 0;
	d->playing = to > from;
	d->paused = false;
	d->audioStatus = d->playing ? AUDIO_PLAYING : AUDIO_ENDED;
	return true;
}

static uint32_t toc(struct Atapi* d) {
	uint8_t* r = d->reply;
	bool const time = d->packet[1] & 2;
	int const format = d->packet[2] & 15 ? d->packet[2] & 15 : d->packet[9] >> 6;
	uint32_t n = 4;
	r[2] = d->toc.first_track;
	r[3] = d->toc.last_track;
	if (format == 0) {
		int const from = d->packet[6];
		for (int t = d->toc.first_track; t <= d->toc.last_track + 1; t++) {
			bool const out = t > d->toc.last_track;
			if (!out && t < from) continue;
			const struct TocTrack* k = &d->toc.tracks[out ? 100 : t];
			r[n + 1] = 0x10 | (out ? d->toc.tracks[d->toc.last_track].control : k->control);
			r[n + 2] = out ? 0xAA : (uint8_t) t;
			if (time) msf(&r[n + 5], (int32_t) k->lba);
			else be32(&r[n + 4], k->lba);
			n += 8;
		}
	} else if (format == 1) {
		const struct TocTrack* k = &d->toc.tracks[d->toc.first_track];
		r[2] = r[3] = 1;
		r[5] = 0x10 | k->control;
		r[6] = d->toc.first_track;
		if (time) msf(&r[9], (int32_t) k->lba);
		else be32(&r[8], k->lba);
		n = 12;
	}
	be16(r, n - 2);
	return n;
}

static uint32_t subChannel(struct Atapi* d) {
	uint8_t* r = d->reply;
	bool const time = d->packet[1] & 2;
	r[1] = d->audioStatus;
	if (d->audioStatus == AUDIO_ENDED) d->audioStatus = AUDIO_NONE;  // (told once)
	if (!(d->packet[2] & 0x40)) return 4;
	int const format = d->packet[3];
	if (format != 1) {  // the catalogue number or a track's ISRC: none
		be16(r + 2, 20);
		r[4] = (uint8_t) format;
		return 24;
	}
	int32_t const lba = d->playing ? d->audioAt : d->lba;
	int const t = trackAt(d, lba);
	int32_t const in = lba - (int32_t) d->toc.tracks[t].lba;
	be16(r + 2, 12);
	r[4] = 1;
	r[5] = 0x10 | d->toc.tracks[t].control;
	r[6] = (uint8_t) t;
	r[7] = 1;
	if (time) {
		msf(&r[9], lba);
		msf(&r[13], in - 150);
	} else {
		be32(&r[8], (uint32_t) lba);
		be32(&r[12], (uint32_t) in);
	}
	return 16;
}

static uint32_t modeSense(struct Atapi* d, uint32_t header) {
	uint8_t* r = d->reply;
	int const page = d->packet[2] & 0x3F;
	uint32_t n = header;
	if (page == 0x01 || page == 0x3F) {  // error recovery
		r[n] = 0x01;
		r[n + 1] = 6;
		n += 8;
	}
	if (page == 0x0E || page == 0x3F) {  // how the sound is played
		static const uint8_t audio[16] = { 0x0E, 14, 4, 0, 0, 0, 0, 75, 1, 255, 2, 255 };
		memcpy(r + n, d->modeSelect[0] == 0x0E ? d->modeSelect : audio, 16);
		n += 16;
	}
	if (page == 0x2A || page == 0x3F) {  // what the drive can do
		r[n] = 0x2A;
		r[n + 1] = 18;
		r[n + 4] = 0x71;  // plays sound, reads Mode 2 and several sessions
		r[n + 5] = 0x03;
		r[n + 6] = 0x29;
		be16(r + n + 8, 16 * 176);
		be16(r + n + 10, 256);
		be16(r + n + 12, 128);
		be16(r + n + 14, 16 * 176);
		n += 20;
	}
	if (header == 8) be16(r, n - 2);
	else r[0] = (uint8_t) (n - 1);
	r[header == 8 ? 2 : 1] = 0x01;  // a 120 mm data disc
	return n;
}

// A SCSI drive's has a description of its sectors after the header, unless it's asked to leave that out
static uint32_t describe(struct Atapi* d, uint32_t header, uint32_t n) {
	if (!d->scsi || !n || d->packet[1] & 8) return n;
	memmove(d->reply + header + 8, d->reply + header, n - header);
	memset(d->reply + header, 0, 8);
	d->reply[header + 6] = 8;  // (of 2048 bytes)
	d->reply[header == 4 ? 0 : 1] = (uint8_t) (d->reply[header == 4 ? 0 : 1] + 8);
	d->reply[header == 4 ? 3 : 7] = 8;
	return n + 8;
}

// The parts of a raw sector that a READ CD asks for: how much that is, and into `to` unless it's NULL
static uint32_t sectorParts(const uint8_t* raw, unsigned flags, uint8_t* to) {
	bool const two = raw[15] == 2, form2 = two && raw[18] & 0x20;
	struct { bool wanted; unsigned at, size; } const parts[5] = {
		{ flags & 0x80, 0, 12 }, { flags & 0x20, 12, 4 }, { flags & 0x40, 16, two ? 8 : 0 },
		{ flags & 0x10, two ? 24 : 16, form2 ? 2328 : 2048 }, { flags & 0x08, two ? 2072 : 2064, form2 ? 0 : two ? 280 : 288 } };
	uint32_t n = 0;
	for (int i = 0; i < 5; i++) {
		if (!parts[i].wanted) continue;
		if (to) memcpy(to + n, raw + parts[i].at, parts[i].size);
		n += parts[i].size;
	}
	return n;
}
// How much of each sector the read in the packet gives. (A READ CD goes by its first.)
static uint32_t unitOf(struct Atapi* d) {
	if (d->packet[0] != 0xBE) return 2048;
	uint8_t raw[2352 + 96];
	if (!d->disc || !isData(d, trackAt(d, (int32_t) get32(d->packet + 2)))) return 2352;
	discReadRaw(d->disc, (int32_t) get32(d->packet + 2), raw);
	return sectorParts(raw, d->packet[9], NULL);
}

static uint32_t burst(const struct Atapi* d);

// Whether a read can start at a sector without a seek
static bool at(struct Atapi* d, int32_t lba) {
	if (!d->caches) return lba == d->lba;
	if (lba >= d->keptFrom && lba <= d->keptTo) return true;
	d->keptFrom = d->keptTo = lba;
	return false;
}
// How long the next part of a read takes
static int64_t readTime(const struct Atapi* d) {
	if (d->caches && d->lba < d->keptTo) return TIME_COMMAND;
	return (int64_t) (burst(d) + d->unit - 1) / d->unit * d->sectorTime;
}

// Runs the packet: false when it fails, with the sense set. Its reply's size goes in d->left.
static bool execute(struct Atapi* d, int64_t* time) {
	const uint8_t* c = d->packet;
	int32_t const end = (int32_t) d->toc.tracks[100].lba;
	bool const needsDisc = c[0] == 0x00 || c[0] == 0x25 || c[0] == 0x28 || c[0] == 0xA8 || (c[0] >= 0x42 && c[0] <= 0x48 && c[0] != 0x46) || c[0] == 0xA5 || c[0] == 0xBE;
	if (c[0] != 0x03) d->key = d->asc = d->ascq = 0;
	if (needsDisc && !d->disc) return fail(d, 2, 0x3A);
	if (d->swapped && c[0] != 0x03 && c[0] != 0x12) {
		d->swapped = false;
		return fail(d, 6, 0x28);
	}
	memset(d->reply, 0, sizeof d->reply);
	uint32_t n = 0, most = 0;
	switch (c[0]) {
	case 0x00: break;  // TEST UNIT READY
	case 0x03:  // REQUEST SENSE
		d->reply[0] = 0x70;
		d->reply[2] = d->key;
		d->reply[7] = 10;
		d->reply[12] = d->asc;
		d->reply[13] = d->ascq;
		if (!d->key && d->audioStatus != AUDIO_NONE) d->reply[13] = d->audioStatus;
		d->key = d->asc = d->ascq = 0;
		n = 18;
		most = c[4];
		break;
	case 0x12:  // INQUIRY
		d->reply[0] = 5;
		d->reply[1] = 0x80;
		d->reply[3] = 0x21;
		d->reply[4] = 31;
		memcpy(d->reply + 8, d->download ? (const uint8_t*) downloadName : d->firmware + NAME_AT, NAME_SIZE);
		n = most = c[4];  // (the rest reads 0: some installers ask for 96 bytes and wait for them all)
		break;
	case 0x15: case 0x55:  // MODE SELECT
		n = c[0] == 0x15 ? c[4] : get16(c + 7);
		d->left = n < sizeof d->modeSelect ? n : sizeof d->modeSelect;
		d->in = false;
		return true;
	case 0x3B: case 0xCC: {  // WRITE BUFFER, and the drive's own that lets firmware in or ends that
		uint32_t const size = c[0] == 0x3B ? get24(c + 6) : get16(c + 7);
		if (size > sizeof d->firmware + FIRMWARE_HEADER || (c[0] == 0xCC && size < NAME_SIZE)) return fail(d, 5, 0x24);
		d->left = size;
		d->in = false;
		return true;
	}
	case 0x3C:  // READ BUFFER
		if (get24(c + 3) + get24(c + 6) > sizeof d->firmware) return fail(d, 5, 0x24);
		d->replyAt = get24(c + 3);
		d->left = get24(c + 6);
		d->in = true;
		return true;
	case 0x1A: n = describe(d, 4, modeSense(d, 4)); most = c[4]; break;
	case 0x5A: n = describe(d, 8, modeSense(d, 8)); most = get16(c + 7); break;
	case 0x1B: d->playing = false; d->audioStatus = AUDIO_NONE; break;  // START STOP UNIT
	case 0x1E: break;  // PREVENT ALLOW MEDIUM REMOVAL
	case 0x25:  // READ CAPACITY
		be32(d->reply, (uint32_t) end - 1);
		be32(d->reply + 4, 2048);
		n = most = 8;
		break;
	case 0x28: case 0xA8: {  // READ
		uint32_t const from = get32(c + 2), count = c[0] == 0x28 ? get16(c + 7) : get32(c + 6);
		if (from >= (uint32_t) end || count > (uint32_t) end - from) return fail(d, 5, 0x21);
		d->playing = false;
		d->audioStatus = AUDIO_NONE;
		if (!at(d, (int32_t) from)) *time += TIME_SEEK;
		d->lba = (int32_t) from;
		d->unit = 2048;
		d->left = count * 2048;
		d->in = true;
		return true;
	}
	case 0xBE: {  // READ CD
		uint32_t const from = get32(c + 2), count = get24(c + 6);
		if (from >= (uint32_t) end || count > (uint32_t) end - from) return fail(d, 5, 0x21);
		if (c[10] & 7) return fail(d, 5, 0x24);  // (sub-channels)
		d->playing = false;
		d->audioStatus = AUDIO_NONE;
		if (!at(d, (int32_t) from)) *time += TIME_SEEK;
		d->lba = (int32_t) from;
		d->unit = unitOf(d);
		d->left = count * d->unit;
		return true;
	}
	case 0x2B:  // SEEK
		d->playing = false;
		d->lba = (int32_t) get32(c + 2);
		break;
	case 0x42: n = subChannel(d); most = get16(c + 7); break;
	case 0x43: n = toc(d); most = get16(c + 7); break;
	case 0x45: case 0xA5: {  // PLAY AUDIO
		int32_t from = (int32_t) get32(c + 2);
		int32_t const count = c[0] == 0x45 ? (int32_t) get16(c + 7) : (int32_t) (get32(c + 6) & 0xFFFFFF);
		if (from == -1) from = d->audioAt;
		if (!count) break;
		if (from < 0 || from >= end) return fail(d, 5, 0x21);
		if (!play(d, from, from + count)) return false;
		break;
	}
	case 0x47: {  // PLAY AUDIO MSF
		int32_t const from = c[3] == 0xFF && c[4] == 0xFF && c[5] == 0xFF ? d->audioAt : fromMsf(c + 3), to = fromMsf(c + 6);
		if (from > to) return fail(d, 5, 0x24);
		if (from == to) {
			d->playing = false;
			d->audioStatus = AUDIO_NONE;
		} else if (!play(d, from, to)) {
			return false;
		}
		break;
	}
	case 0x48: {  // PLAY AUDIO TRACK INDEX
		int const from = c[4], to = c[7] > d->toc.last_track ? d->toc.last_track : c[7];
		if (from > to || from < d->toc.first_track) return fail(d, 5, 0x24);
		if (!play(d, (int32_t) d->toc.tracks[from].lba, (int32_t) d->toc.tracks[to == d->toc.last_track ? 100 : to + 1].lba)) return false;
		break;
	}
	case 0x4B:  // PAUSE RESUME
		if (d->playing) {
			d->paused = !(c[8] & 1);
			d->audioStatus = d->paused ? AUDIO_PAUSED : AUDIO_PLAYING;
		}
		break;
	case 0x4E:  // STOP PLAY
		d->playing = false;
		d->audioStatus = AUDIO_NONE;
		break;
	case 0xBB: break;  // SET CD SPEED
	default: return fail(d, 5, 0x20);
	}
	d->left = n < most ? n : most;
	d->replyAt = 0;
	d->in = true;
	return true;
}

static bool isRead(const struct Atapi* d) {
	return d->packet[0] == 0x28 || d->packet[0] == 0xA8 || d->packet[0] == 0xBE;
}

static void done(struct Atapi* d, bool good) {
	d->status = (uint8_t) (READY | SEEK_DONE | (good ? 0 : ERR));
	d->error = good ? 0 : (uint8_t) (d->key << 4);
	d->reason = REASON_COMMAND | REASON_IN;
	d->bytes = 0;  // (a program that reads as many as this says would take more otherwise)
	d->left = d->size = d->at = 0;
	d->irq = true;
}

// How much of what's left goes over at once: up to the count the program gave, whole sectors when it can
static uint32_t burst(const struct Atapi* d) {
	uint32_t limit = d->bytes && d->bytes != 0xFFFF ? d->bytes : 0xFFFE;
	if (limit >= d->left) return d->left;
	if (isRead(d) && limit >= d->unit) return limit - limit % d->unit;
	return limit & ~1u;
}

// The next n bytes of what's left of a command's reply, into the buffer
static void deliver(struct Atapi* d, uint32_t n) {
	if (isRead(d)) {
		// (a burst smaller than a sector goes on where the last left it)
		for (uint32_t i = 0; i < n;) {
			uint8_t raw[2352 + 96];
			uint32_t const from = d->replyAt % d->unit, part = n - i < d->unit - from ? n - i : d->unit - from;
			if (d->disc) discReadRaw(d->disc, d->lba, raw);
			else memset(raw, 0, sizeof raw);
			if (d->unit == 2048) {
				memcpy(d->buffer + i, raw + (raw[15] == 2 ? 24 : 16) + from, part);
			} else {
				uint8_t given[2352] = { 0 };
				if (d->unit == 2352) memcpy(given, raw, sizeof given);
				else sectorParts(raw, d->packet[9], given);
				memcpy(d->buffer + i, given + from, part);
			}
			i += part;
			d->replyAt += part;
			if (d->replyAt % d->unit == 0) {
				d->lba++;
				if (d->caches && d->lba > d->keptTo) d->keptTo = d->lba;
				if (d->keptTo - d->keptFrom > KEEPS) d->keptFrom = d->keptTo - KEEPS;
			}
		}
	} else {
		memcpy(d->buffer, (d->packet[0] == 0x3C ? d->firmware : d->reply) + d->replyAt, n);
		d->replyAt += n;
	}
	d->left -= n;
}

static void data(struct Atapi* d) {
	uint32_t const n = burst(d);
	d->at = 0;
	d->size = n;
	if (d->in) deliver(d, n);
	d->bytes = (uint16_t) n;
	d->status = READY | SEEK_DONE | DRQ;
	d->reason = d->in ? REASON_IN : 0;
	d->irq = true;
}

static void modeSelected(struct Atapi* d) {  // (its page follows a header of 4 or 8 bytes, and a SCSI drive's description)
	bool const small = d->packet[0] == 0x15;
	uint32_t const header = small ? 4u + (d->scsi ? d->buffer[3] : 0) : 8u + (d->scsi ? d->buffer[7] : 0);
	if (d->left > header) memmove(d->modeSelect, d->buffer + header, d->left - header);
}

void atapiName(struct Atapi* d, const char* name) {
	memcpy(d->firmware + NAME_AT, name, NAME_SIZE);
	d->scsi = true;
}
bool atapiExecute(struct Atapi* d, const uint8_t* packet, int size, int64_t* seek) {
	memset(d->packet, 0, sizeof d->packet);
	memcpy(d->packet, packet, (size_t) (size < 12 ? size : 12));
	if (packet[0] == 0x08) {  // READ of 6 bytes, as one of 10
		memset(d->packet, 0, sizeof d->packet);
		d->packet[0] = 0x28;
		be32(d->packet + 2, get24(packet + 1) & 0x1FFFFF);
		be16(d->packet + 7, packet[4] ? packet[4] : 256);
	}
	*seek = 0;
	d->left = d->replyAt = d->at = d->size = 0;
	d->in = true;
	return execute(d, seek);
}
uint32_t atapiPart(struct Atapi* d) {
	uint32_t const most = isRead(d) ? d->unit : sizeof d->buffer, n = d->left < most ? d->left : most;
	if (d->in) deliver(d, n);
	return n;
}
void atapiGiven(struct Atapi* d) {
	if (d->packet[0] == 0x15 || d->packet[0] == 0x55) modeSelected(d);
	d->left = 0;
}

void atapiRun(struct Atapi* d, int64_t now) {
	if (!d->due || now < d->due) return;
	int const next = d->next;
	d->due = 0;
	d->next = NEXT_NONE;
	switch (next) {
	case NEXT_PACKET:
		d->status = READY | SEEK_DONE | DRQ;
		d->reason = REASON_COMMAND;
		d->at = 0;
		d->size = 12;
		d->in = false;
		break;
	case NEXT_EXECUTE: {
		int64_t time = 0;
		d->left = d->replyAt = 0;
		d->in = true;
		if (!execute(d, &time)) done(d, false);
		else if (!d->left) done(d, true);
		else if (isRead(d)) later(d, now, NEXT_DATA, time + readTime(d));
		else data(d);
		if (d->log) {
			fprintf(stderr, "atapi packet");
			for (int i = 0; i < 12; i++) fprintf(stderr, " %02x", d->packet[i]);
			fprintf(stderr, " -> status %02x sense %x/%02x size %u left %u\n", d->status, d->key, d->asc, d->size, d->left);
		}
		break;
	}
	case NEXT_DATA: data(d); break;
	case NEXT_DONE: done(d, true); break;
	}
}

// The buffer has all gone over
static void emptied(struct Atapi* d, int64_t now) {
	uint32_t const n = d->size;
	d->at = d->size = 0;
	if (d->reason == REASON_COMMAND) {
		memcpy(d->packet, d->buffer, 12);
		later(d, now, NEXT_EXECUTE, TIME_COMMAND);
	} else if (!d->in && d->packet[0] == 0x3B) {  // (32 bytes that aren't the firmware's come first)
		uint32_t const start = get24(d->packet + 3);
		for (uint32_t i = 0; i < n && i < d->left; i++, d->replyAt++) {
			if (d->replyAt >= FIRMWARE_HEADER && start + d->replyAt - FIRMWARE_HEADER < sizeof d->firmware) d->firmware[start + d->replyAt - FIRMWARE_HEADER] = d->buffer[i];
		}
		d->changed = true;
		d->left -= n < d->left ? n : d->left;
		later(d, now, d->left ? NEXT_DATA : NEXT_DONE, TIME_COMMAND);
	} else if (!d->in && d->packet[0] == 0xCC) {
		if (!memcmp(d->buffer, downloadName, NAME_SIZE)) d->download = false;
		else if (!memcmp(d->buffer, d->firmware + NAME_AT, NAME_SIZE)) d->download = true;
		later(d, now, NEXT_DONE, TIME_COMMAND);
	} else if (!d->in) {  // (MODE SELECT's)
		modeSelected(d);
		later(d, now, NEXT_DONE, TIME_COMMAND);
	} else if (d->left) {
		later(d, now, NEXT_DATA, isRead(d) ? readTime(d) : TIME_COMMAND);
	} else {
		later(d, now, NEXT_DONE, TIME_COMMAND);
	}
}

bool atapiHasData(const struct Atapi* d) {
	return (d->status & DRQ) && d->in;
}

static void identify(struct Atapi* d) {
	static const char model[] = "MATSHITA CR-589                         ", firmware[] = "GS0N    ";
	memset(d->buffer, 0, 512);
	d->buffer[0] = 0x80;  // removable, 12 byte packets
	d->buffer[1] = 0x85;  // a CD-ROM drive
	for (int i = 0; i < 40; i++) d->buffer[54 + (i ^ 1)] = (uint8_t) (d->model ? d->model : model)[i];
	for (int i = 0; i < 8; i++) d->buffer[46 + (i ^ 1)] = (uint8_t) firmware[i];
	d->buffer[99] = 0x0F;  // LBA, DMA, and IORDY, which can be turned off (the dance games ask for that)
	d->at = 0;
	d->size = 512;
	d->left = 0;
	d->bytes = 512;
	d->in = true;
	d->error = 0;
	d->reason = REASON_IN;
	d->status = READY | SEEK_DONE | DRQ;
	d->irq = true;
}

static void command(struct Atapi* d, int64_t now, uint8_t v) {
	d->irq = false;
	if (d->log && v != 0xA0) fprintf(stderr, "atapi command %02x feature %02x reason %02x head %02x\n", v, d->feature, d->reason, d->head);
	if ((d->head & 0x10) && v != 0x90) return;  // (there's no second drive)
	switch (v) {
	case 0x08: atapiReset(d); break;
	case 0xA0: later(d, now, NEXT_PACKET, 200); break;
	case 0xA1: identify(d); break;
	case 0x90:  // the drives' self test
		signature(d);
		d->error = 1;
		d->status = 0;
		d->irq = true;
		break;
	case 0xEF: case 0xE0: case 0xE1: case 0xE2: case 0xE3: case 0xE5:  // features and power: nothing to do
		d->status = READY | SEEK_DONE;
		d->error = 0;
		if (v == 0xE5) d->reason = 0xFF;
		d->irq = true;
		break;
	default:  // (EC, IDENTIFY DEVICE, among them: it fails with the signature that says what this is)
		if (v == 0xEC) signature(d);
		d->status = READY | ERR;
		d->error = 4;
		d->irq = true;
	}
}

uint16_t atapiRead(struct Atapi* d, int64_t now, int port, bool controlBlock) {
	atapiRun(d, now);
	bool const none = d->head & 0x10;
	if (controlBlock) return port == 6 && !none ? d->status : 0;
	switch (port) {
	case 0: {
		if (!atapiHasData(d) || none) return 0;
		uint16_t v = d->buffer[d->at];
		if (d->at + 1 < d->size) v |= (uint16_t) (d->buffer[d->at + 1] << 8);
		d->at += 2;
		if (d->at >= d->size) emptied(d, now);
		return v;
	}
	case 1: return none ? 0 : d->error;
	case 2: return d->reason;
	case 3: return d->sector;
	case 4: return d->bytes & 0xFF;
	case 5: return d->bytes >> 8;
	case 6: return d->head;
	}
	if (none) return 0;
	d->irq = false;
	return d->status;
}

void atapiWrite(struct Atapi* d, int64_t now, int port, bool controlBlock, uint16_t v) {
	atapiRun(d, now);
	if (controlBlock) {
		if (port != 6) return;
		if ((d->control & 4) && !(v & 4)) atapiReset(d);  // (its reset bit let go)
		d->control = (uint8_t) v;
		return;
	}
	switch (port) {
	case 0:
		if (!(d->status & DRQ) || d->in) return;
		d->buffer[d->at] = (uint8_t) v;
		d->buffer[d->at + 1] = (uint8_t) (v >> 8);
		d->at += 2;
		if (d->at >= d->size) emptied(d, now);
		return;
	case 1: d->feature = (uint8_t) v; return;
	case 2: d->reason = (uint8_t) v; return;
	case 3: d->sector = (uint8_t) v; return;
	case 4: d->bytes = (uint16_t) ((d->bytes & 0xFF00) | (v & 0xFF)); return;
	case 5: d->bytes = (uint16_t) ((d->bytes & 0xFF) | (v & 0xFF) << 8); return;
	case 6: d->head = (uint8_t) v; return;
	}
	command(d, now, (uint8_t) v);
}

void atapiAudio(struct Atapi* d, int16_t* samples, int n) {
	for (int i = 0; i < n && d->playing && !d->paused; i++) {
		if (d->audioHeld != d->audioAt) {
			discReadRaw(d->disc, d->audioAt, d->audio);
			d->audioHeld = d->audioAt;
		}
		const uint8_t* s = d->audio + d->audioSample * 4;
		for (int k = 0; k < 2; k++) {
			int const v = samples[i * 2 + k] + (((int16_t) (s[k * 2] | s[k * 2 + 1] << 8)) * 3 >> 2);
			samples[i * 2 + k] = (int16_t) (v > 32767 ? 32767 : v < -32768 ? -32768 : v);
		}
		if (++d->audioSample == 588) {
			d->audioSample = 0;
			if (++d->audioAt >= d->audioEnd) {
				d->playing = false;
				d->audioStatus = AUDIO_ENDED;
			}
		}
	}
}

// All but the disc in it. What's loaded is brought into range (see psx.h)
void atapiState(struct Atapi* d, struct SaveState* s, int64_t now) {
	stateBytes(s, d->firmware, sizeof *d - offsetof(struct Atapi, firmware));
	if (!s->load || !s->data) return;
	STATE_BOOLS(&d->download, &d->swapped, &d->irq, &d->in, &d->playing, &d->paused);
	if (d->due) stateCycle(&d->due, now, CPU_HZ * 60LL);
	if (d->size > sizeof d->buffer) d->size = sizeof d->buffer;
	if (d->at + 2 > sizeof d->buffer) d->at = 0;
	int32_t const end = (int32_t) d->toc.tracks[100].lba;
	d->unit = 2048;
	if (isRead(d) && d->disc && get32(d->packet + 2) < (uint32_t) end) d->unit = unitOf(d);
	if (!d->unit) d->unit = 2048;
	// (a command's reply other than sectors is within its buffer, and what it sends within its page's)
	if (d->packet[0] == 0x3C || d->packet[0] == 0x3B) {
		uint32_t const size = sizeof d->firmware + (d->packet[0] == 0x3B ? FIRMWARE_HEADER : 0);
		if (d->replyAt > size || d->left > size - d->replyAt) d->replyAt = d->left = 0;
	} else if (!isRead(d) || !d->disc) {
		if (d->left > sizeof d->modeSelect && !d->in) d->left = 0;
		if (d->replyAt > sizeof d->reply || d->left > sizeof d->reply - d->replyAt) d->replyAt = d->left = 0;
	} else if (d->lba < 0 || d->lba > end || d->left / d->unit > (uint32_t) (end - d->lba)) {
		d->lba = 0;
		d->left = d->replyAt = 0;
	}
	if (!d->disc || d->audioAt < 0 || d->audioAt >= end) d->playing = false;
	if (d->audioEnd > end) d->audioEnd = end;
	if (d->audioSample >= 588) d->audioSample = 0;
}

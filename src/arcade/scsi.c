/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade/scsi.h"

#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "psx.h"

// Written from what NCR's 53C90 data book and the SCSI-2 standard say, with MAME read for what the games ask of it. The
// bus goes a phase and a byte at a time, without its handshakes' own times; the drive is a 4x one.

enum { COUNT_ZERO = 0x10, GROSS_ERROR = 0x40, INTERRUPT = 0x80 };                                // status
enum { FUNCTION = 8, SERVICE = 0x10, GONE = 0x20, ILLEGAL = 0x40, BUS_RESET = 0x80 };             // reasons
enum { DATA_OUT, DATA_IN, COMMAND, STATUS, MESSAGE_OUT = 6, MESSAGE_IN, FREE = 16, THINKS };      // the drive's phase; bit 0: to the computer
enum { IDLE, SELECTS, NOBODY, SENDS, SENT, MOVES, MOVED, COMPLETES, PADS, RESETS };
enum { TIME_SELECT = 200, TIME_COMMAND = 8000, TIME_SECTOR = 112896, REJECT = 7 };
enum { TIME_DISK_COMMAND = 10000, TIME_DISK_SECTOR = 4200, TIME_DISK_TURN = 188000, TIME_DISK_SEEK = 600000 };        // (4 MB a second; half a turn; all the way across)
enum { FEATURES = 0x40 };                                                                        // config 2: the counter's third byte

static void later(struct Scsi* s, int64_t now, int64_t time) {
	s->ready = false;
	s->due = now + time;
}

static void enter(struct Scsi* s, int phase) {
	s->phase = (uint8_t) phase;
	s->ready = phase < FREE;
	if (phase < FREE) s->lines = (uint8_t) phase;
}

// --- a hard disk

static bool diskFails(struct ScsiDisk* d, uint8_t key, uint8_t asc) {
	d->key = key, d->asc = asc;
	d->left = 0;
	return false;
}
static bool diskReplies(struct Scsi* s, uint32_t size, uint32_t most) {  // from the buffer
	s->disk->left = size < most ? size : most;
	return true;
}

static bool diskObey(struct Scsi* s, int64_t* seek) {
	struct ScsiDisk* d = s->disk;
	const uint8_t* const c = s->packet;
	uint8_t* const out = s->drive.buffer;
	uint32_t const all = ataSectors(d->file);
	uint8_t const key = d->key, asc = d->asc;
	d->key = d->asc = 0;
	d->left = 0, d->in = true, d->sectors = false;
	if ((c[1] >> 5) && c[0] != 0x03 && c[0] != 0x12) return diskFails(d, 5, 0x25);  // (it's all one unit)
	switch (c[0]) {
	case 0x00: case 0x1B: case 0x1E: case 0x2F: case 0x35: return true;  // ready; start, lock, verify, flush: nothing to do
	case 0x01: case 0x0B: case 0x2B: return true;                       // (seeks)
	case 0x03:
		memset(out, 0, 18);
		out[0] = 0x70, out[2] = key, out[7] = 10, out[12] = asc;
		return diskReplies(s, 18, c[4]);
	case 0x12:
		memset(out, 0, 36);
		out[0] = c[1] >> 5 ? 0x7F : 0, out[2] = 2, out[3] = 2, out[4] = 31;
		memcpy(out + 8, "ARQ     HARD DISK       1.0 ", 28);
		return diskReplies(s, 36, c[4]);
	case 0x15:
		d->in = false;
		return diskReplies(s, c[4], sizeof s->drive.buffer);
	case 0x1A: {
		const uint16_t* const about = ataIdentity(d->file);
		uint32_t const cylinders = about[1];
		int const page = c[2] & 0x3F;
		uint32_t n = 4;
		memset(out, 0, 64);
		if (!(c[1] & 8)) {
			out[3] = 8;
			out[n + 1] = (uint8_t) (all >> 16), out[n + 2] = (uint8_t) (all >> 8), out[n + 3] = (uint8_t) all;
			out[n + 6] = ATA_SECTOR >> 8;
			n += 8;
		}
		if (page == 3 || page == 0x3F) {
			out[n] = 3, out[n + 1] = 0x16, out[n + 3] = (uint8_t) about[3];
			out[n + 11] = (uint8_t) about[6], out[n + 12] = ATA_SECTOR >> 8, out[n + 15] = 1;
			n += 24;
		}
		if (page == 4 || page == 0x3F) {
			out[n] = 4, out[n + 1] = 0x16;
			out[n + 2] = (uint8_t) (cylinders >> 16), out[n + 3] = (uint8_t) (cylinders >> 8), out[n + 4] = (uint8_t) cylinders, out[n + 5] = (uint8_t) about[3];
			out[n + 20] = 5400 >> 8, out[n + 21] = 5400 & 0xFF;
			n += 24;
		}
		if (page && n < 28) return diskFails(d, 5, 0x24);
		out[0] = (uint8_t) (n - 1);
		return diskReplies(s, n, c[4]);
	}
	case 0x25: {
		uint32_t const last = all - 1;
		uint8_t const reply[8] = { (uint8_t) (last >> 24), (uint8_t) (last >> 16), (uint8_t) (last >> 8), (uint8_t) last, 0, 0, ATA_SECTOR >> 8, 0 };
		memcpy(out, reply, sizeof reply);
		return diskReplies(s, 8, 8);
	}
	case 0x08: case 0x0A: case 0x28: case 0x2A: {
		bool const brief = c[0] < 0x20;
		uint32_t const at = brief ? (uint32_t) (c[1] & 0x1F) << 16 | (uint32_t) c[2] << 8 | c[3] : (uint32_t) c[2] << 24 | (uint32_t) c[3] << 16 | (uint32_t) c[4] << 8 | c[5];
		uint32_t const n = brief ? c[4] ? c[4] : 256 : (uint32_t) c[7] << 8 | c[8];
		if (at >= all || n > all - at) return diskFails(d, 5, 0x21);
		if (at != d->arm) *seek = TIME_DISK_TURN + (int64_t) TIME_DISK_SEEK * (at > d->arm ? at - d->arm : d->arm - at) / all;
		d->at = at, d->left = n * ATA_SECTOR;
		d->arm = at + n;
		d->sectors = true, d->in = !(c[0] & 2);
		return true;
	}
	}
	return diskFails(d, 5, 0x20);
}
static uint32_t diskPart(struct Scsi* s) {  // the next of what it moves
	struct ScsiDisk* d = s->disk;
	if (!d->sectors) {
		uint32_t const n = d->left;
		if (d->in) d->left = 0;
		return n;
	}
	if (d->in) {
		if (!ataSector(d->file, &d->kept, d->at, s->drive.buffer)) memset(s->drive.buffer, 0, ATA_SECTOR), d->key = 3, d->asc = 0x11, s->result = 2;
		d->at++, d->left -= ATA_SECTOR;
	}
	return ATA_SECTOR;
}
static void diskGiven(struct Scsi* s) {
	struct ScsiDisk* d = s->disk;
	if (!d->sectors) {
		d->left = 0;
		return;
	}
	if (ataSectorPut(d->file, &d->kept, d->at, s->drive.buffer)) d->changed = true;
	else d->key = 3, d->asc = 0x0C, s->result = 2;
	d->at++, d->left -= ATA_SECTOR;
}

// --- the drive

static void enterPart(struct Scsi* s, int64_t now) {  // of a hard disk's
	struct ScsiDisk* d = s->disk;
	enter(s, d->in ? DATA_IN : DATA_OUT);
	if (d->sectors && d->in) {
		s->sectorAt += TIME_DISK_SECTOR;
		if (s->sectorAt < now) s->sectorAt = now;
		later(s, s->sectorAt, 0);
	} else {
		s->size = diskPart(s);
	}
}

static void next(struct Scsi* s, int64_t now) {  // the next part of its data, or its status
	s->at = s->size = 0;
	if (!(s->disk ? s->disk->left : s->drive.left)) {
		enter(s, STATUS);
		return;
	}
	if (s->disk) {
		enterPart(s, now);
		return;
	}
	bool const sectors = s->drive.packet[0] == 0x28 || s->drive.packet[0] == 0xA8;
	enter(s, s->drive.in ? DATA_IN : DATA_OUT);
	if (sectors) {  // (it reads on while its last sector is taken)
		s->sectorAt += TIME_SECTOR;
		if (s->sectorAt < now) s->sectorAt = now;
		later(s, s->sectorAt, 0);
	} else {
		s->size = atapiPart(&s->drive);
	}
}

static int length(uint8_t command) {
	return command < 0x20 ? 6 : command >= 0xA0 && command < 0xC0 ? 12 : command < 0xA0 ? 10 : 6;
}

static void obey(struct Scsi* s, int64_t now) {
	int64_t seek = 0;
	bool const good = s->disk ? diskObey(s, &seek) : atapiExecute(&s->drive, s->packet, s->packetAt, &seek);
	s->result = good ? 0 : 2;
	if (!good) s->drive.left = 0;
	if (s->log) {
		fprintf(stderr, "scsi packet");
		for (int i = 0; i < s->packetAt; i++) fprintf(stderr, " %02x", s->packet[i]);
		fprintf(stderr, " -> %s sense %x/%02x left %u\n", good ? "good" : "fails", s->disk ? s->disk->key : s->drive.key, s->disk ? s->disk->asc : s->drive.asc, s->disk ? s->disk->left : s->drive.left);
	}
	s->packetAt = 0;
	enter(s, THINKS);
	later(s, now, (s->disk ? TIME_DISK_COMMAND : TIME_COMMAND) + seek);
	s->sectorAt = s->due;
}

static void driveTakes(struct Scsi* s, int64_t now, uint8_t v, bool last) {
	switch (s->phase) {
	case MESSAGE_OUT:
		if (s->messageAt < sizeof s->message) s->message[s->messageAt++] = v;
		if (last) s->attention = false;
		if (s->attention) return;
		// (an extended message, about the bus's speed or width, isn't one it knows)
		if ((s->messageAt > 1 && s->message[1] == 1) || s->message[0] == 1) s->answer = REJECT, enter(s, MESSAGE_IN);
		else enter(s, COMMAND);
		s->messageAt = 0;
		return;
	case COMMAND:
		s->packet[s->packetAt++] = v;
		if (s->packetAt >= length(s->packet[0])) obey(s, now);
		return;
	case DATA_OUT:
		if (s->at < sizeof s->drive.buffer) s->drive.buffer[s->at++] = v;
		if (s->at >= s->size) {
			if (s->disk) {
				diskGiven(s);
				next(s, now);
				return;
			}
			atapiGiven(&s->drive);
			enter(s, STATUS);
		}
		return;
	}
}

static uint8_t driveGives(struct Scsi* s, int64_t now) {
	switch (s->phase) {
	case DATA_IN: {
		uint8_t const v = s->drive.buffer[s->at++];
		if (s->at >= s->size) next(s, now);
		return v;
	}
	case STATUS:
		s->answer = 0;
		enter(s, MESSAGE_IN);
		return s->result;
	case MESSAGE_IN:
		s->ready = false;  // (until the computer accepts it)
		return s->answer;
	}
	return 0;
}

// --- the chip

static void push(struct Scsi* s, uint8_t v) {
	if (s->fill < sizeof s->fifo) s->fifo[s->fill++] = v;
}
static uint8_t pop(struct Scsi* s) {
	if (!s->fill) return 0;
	uint8_t const v = s->fifo[0];
	memmove(s->fifo, s->fifo + 1, --s->fill);
	return v;
}

static void finish(struct Scsi* s, int reasons) {
	s->doing = IDLE;
	s->reasons |= (uint8_t) reasons;
}

static void counted(struct Scsi* s) {
	if (s->counter && !--s->counter) s->status |= COUNT_ZERO;
}

static bool outward(const struct Scsi* s) {
	return !(s->phase & 1);
}

static void go(struct Scsi* s, int64_t now) {
	switch (s->doing) {
	case SENDS:  // a selection's message and command
		while (s->fill && s->ready && outward(s)) {
			bool const isMessage = s->phase == MESSAGE_OUT, stops = (s->commands[0] & 0x7F) == 0x43;
			driveTakes(s, now, pop(s), isMessage && !stops);
			if (isMessage && stops) {
				s->step = 1;
				finish(s, FUNCTION | SERVICE);
				return;
			}
			s->step = 3;
		}
		if (s->phase != MESSAGE_OUT && s->phase != COMMAND) s->doing = SENT;
		else return;
		// fallthrough
	case SENT:
		if (!s->ready) return;
		s->step = 4;
		finish(s, FUNCTION | SERVICE);
		return;
	case MOVES:
		if (!s->ready) return;
		if (s->phase != s->moves) {
			finish(s, SERVICE);
			return;
		}
		if (outward(s)) {
			while (s->fill && s->ready && s->phase == s->moves) driveTakes(s, now, pop(s), s->fill == 1 && !(s->dma && s->counter));
			if (!s->fill && (!s->dma || !s->counter)) s->doing = MOVED;
		} else if (!s->dma) {
			bool const isMessage = s->phase == MESSAGE_IN;
			push(s, driveGives(s, now));
			if (isMessage) finish(s, FUNCTION); else s->doing = MOVED;
		} else {
			return;  // (the DMA takes them)
		}
		if (s->doing == MOVED && s->ready) finish(s, SERVICE);
		return;
	case MOVED:
		if (s->ready) finish(s, SERVICE);
		return;
	case COMPLETES:
		if (!s->ready) return;
		if (s->phase == STATUS) push(s, driveGives(s, now));
		if (s->phase != MESSAGE_IN) {
			finish(s, SERVICE);
			return;
		}
		push(s, driveGives(s, now));
		finish(s, FUNCTION);
		return;
	case PADS:
		while (s->ready && s->counter && s->phase == s->moves) {
			if (outward(s)) driveTakes(s, now, 0, s->counter == 1); else driveGives(s, now);
			counted(s);
		}
		if (!s->counter) finish(s, FUNCTION);
		else if (s->ready) finish(s, SERVICE);
		return;
	}
}

static void start(struct Scsi* s, int64_t now) {
	uint8_t const v = s->commands[0], c = v & 0x7F;
	bool const on = s->phase != FREE;
	if (s->log) fprintf(stderr, "scsi command %02x, count %u, fifo %u, phase %u\n", v, s->count, s->fill, s->phase);
	s->dma = v & 0x80;
	if (s->dma) {
		uint32_t const most = s->config[1] & FEATURES ? 0xFFFFFF : 0xFFFF;
		s->counter = s->count & most ? s->count & most : most + 1;
		s->status &= (uint8_t) ~COUNT_ZERO;
		if (!(s->config[1] & FEATURES)) s->count = 0xA20000 | (s->count & 0xFFFF);  // (then the third byte tells which chip it is)
	} else {
		s->counter = 0;
	}
	switch (c) {
	case 0x00: case 0x01: case 0x44:  // nothing, empty the FIFO, allow being selected
		if (c == 1) s->fill = 0;
		break;
	case 0x02: scsiReset(s); return;
	case 0x03:
		enter(s, FREE);
		atapiReset(&s->drive);
		s->due = INT64_MAX;
		s->doing = RESETS;
		s->chipDue = now + 1000;
		return;
	case 0x41: case 0x42: case 0x43: case 0x46:
		if (on) goto illegal;
		s->step = 0;
		s->doing = s->id == s->target ? SELECTS : NOBODY;
		s->chipDue = now + (s->doing == SELECTS ? TIME_SELECT : (int64_t) 8192 * (s->clocks ? s->clocks : 8) * (s->timeout ? s->timeout : 1) * 2);
		return;
	case 0x45: finish(s, FUNCTION); return;
	case 0x10: case 0x18:
		if (!on) goto illegal;
		s->moves = s->phase < FREE ? s->phase : s->lines;
		s->doing = c == 0x10 ? MOVES : PADS;
		go(s, now);
		return;
	case 0x11:
		if (!on) goto illegal;
		s->doing = COMPLETES;
		go(s, now);
		return;
	case 0x12:
		if (!on) goto illegal;
		if (s->answer == REJECT) {
			s->answer = 0;
			enter(s, COMMAND);
			finish(s, SERVICE);
		} else {
			enter(s, FREE);
			finish(s, GONE);
		}
		return;
	case 0x1A: s->attention = true; break;
	case 0x1B: s->attention = false; break;
	default:
	illegal:
		s->reasons |= ILLEGAL;
		return;
	}
	if (s->waiting && --s->waiting) {
		s->commands[0] = s->commands[1];
		start(s, now);
	}
}

void scsiRun(struct Scsi* s, int64_t now) {
	if (s->chipDue <= now) {
		s->chipDue = INT64_MAX;
		if (s->doing == NOBODY) {
			finish(s, GONE);
		} else if (s->doing == RESETS) {
			s->doing = IDLE, s->waiting = 0;
			if (!(s->config[0] & 0x40)) s->reasons |= BUS_RESET;
		} else if (s->doing == SELECTS) {
			s->attention = (s->commands[0] & 0x7F) != 0x41;
			s->packetAt = s->messageAt = 0;
			enter(s, s->attention ? MESSAGE_OUT : COMMAND);
			s->doing = SENDS;
			go(s, now);
		}
	}
	if (s->due <= now) {
		s->due = INT64_MAX;
		if (s->phase == THINKS) {
			next(s, now);
		} else if (s->phase == DATA_IN) {
			s->size = s->disk ? diskPart(s) : atapiPart(&s->drive);
			s->at = 0;
			s->ready = true;
		}
		go(s, now);
	}
}

int64_t scsiNext(const struct Scsi* s) {
	return s->due < s->chipDue ? s->due : s->chipDue;
}

bool scsiIrq(const struct Scsi* s) {
	return s->reasons;
}

bool scsiHas(const struct Scsi* s) {
	return s->doing == MOVES && s->dma && s->counter && s->ready && s->phase == s->moves && !outward(s);
}
uint8_t scsiTake(struct Scsi* s, int64_t now) {
	uint8_t const v = driveGives(s, now);
	counted(s);
	if (!s->counter) s->doing = MOVED;
	go(s, now);
	return v;
}
bool scsiWants(const struct Scsi* s) {
	return s->dma && s->counter && s->fill < sizeof s->fifo && ((s->doing == MOVES && s->phase == s->moves && outward(s)) || s->doing == SENDS || s->doing == SELECTS);
}
void scsiGive(struct Scsi* s, int64_t now, uint8_t v) {
	push(s, v);
	counted(s);
	go(s, now);
}

uint8_t scsiRead(struct Scsi* s, int64_t now, int reg) {
	scsiRun(s, now);
	switch (reg) {
	case 0: return (uint8_t) s->counter;
	case 1: return (uint8_t) (s->counter >> 8);
	case 2: return pop(s);
	case 3: return s->commands[0];
	case 4: {
		uint8_t const v = (uint8_t) (s->status | (s->reasons ? INTERRUPT : 0) | (s->phase == FREE ? 0 : s->lines));
		if (s->reasons) s->status &= (uint8_t) ~GROSS_ERROR;
		return v;
	}
	case 5: {
		uint8_t const v = s->reasons;
		if (s->log && v) fprintf(stderr, "scsi interrupt %02x, step %u, counter %u, phase %u\n", v, s->step, s->counter, s->phase);
		s->reasons = 0;
		if (v) {
			s->step = 0;
			if (s->waiting && --s->waiting) {
				s->commands[0] = s->commands[1];
				start(s, now);
			}
		}
		return v;
	}
	case 6: return s->step;
	case 7: return s->fill;
	case 8: return s->config[0];
	case 11: return s->config[1];
	case 12: return s->config[2];
	case 13: return s->config[3];
	case 14: return s->config[1] & FEATURES ? (uint8_t) (s->counter >> 16) : (uint8_t) (s->count >> 16);
	}
	return 0;
}

void scsiWrite(struct Scsi* s, int64_t now, int reg, uint8_t v) {
	scsiRun(s, now);
	switch (reg) {
	case 0: s->count = (s->count & 0xFFFF00) | v; break;
	case 1: s->count = (s->count & 0xFF00FF) | (uint32_t) v << 8; break;
	case 2:
		push(s, v);
		go(s, now);
		break;
	case 3:
		if ((v & 0x7F) == 2 || (v & 0x7F) == 3) s->waiting = 0;
		if (s->waiting == 2) {
			s->status |= GROSS_ERROR;
			break;
		}
		s->commands[s->waiting++] = v;
		if (s->waiting == 1) start(s, now);
		break;
	case 4: s->id = v & 7; break;
	case 5: s->timeout = v; break;
	case 8: s->config[0] = v; break;
	case 9: s->clocks = v & 7; break;
	case 11: s->config[1] = v; break;
	case 12: s->config[2] = v; break;
	case 13: s->config[3] = v; break;
	case 14: s->count = (s->count & 0xFFFF) | (uint32_t) v << 16; break;
	}
}

void scsiReset(struct Scsi* s) {
	uint8_t const own = s->config[0] & 7;
	bool const log = s->log;
	memset(s, 0, offsetof(struct Scsi, drive));
	s->log = log;
	s->config[0] = own;
	s->clocks = 2;
	enter(s, FREE);
	s->due = s->chipDue = INT64_MAX;
}

void scsiInit(struct Scsi* s, struct Disc* disc, int id) {
	memset(s, 0, sizeof *s);
	atapiInit(&s->drive, disc);
	atapiName(&s->drive, "TOSHIBA CD-ROM XM-5401TA3605");
	s->target = (uint8_t) id;
	scsiReset(s);
}

void scsiInitDisk(struct Scsi* s, struct ScsiDisk* disk, int id) {
	memset(s, 0, sizeof *s);
	atapiInit(&s->drive, NULL);
	s->disk = disk;
	s->target = (uint8_t) id;
	scsiReset(s);
}

void scsiState(struct Scsi* s, struct SaveState* state, int64_t now) {
	bool const log = s->log;
	stateBytes(state, s, offsetof(struct Scsi, drive));
	atapiState(&s->drive, state, now);
	if (s->disk) {
		stateBytes(state, s->disk, offsetof(struct ScsiDisk, file));
		if (state->load && state->data) {
			struct ScsiDisk* d = s->disk;
			STATE_BOOLS(&d->sectors, &d->in);
			ataKeptLoaded(&d->kept);
			uint32_t const all = ataSectors(d->file);
			if (d->at > all) d->at = all;
			if (d->arm > all) d->arm = all;
			if (d->sectors) {
				d->left -= d->left % ATA_SECTOR;
				if (d->left / ATA_SECTOR > all - d->at) d->left = 0;
			} else if (d->left > sizeof s->drive.buffer) {
				d->left = 0;
			}
			d->changed = true;  // (what's written may be older or newer than what's in its file)
		}
	}
	if (!state->load || !state->data) return;
	STATE_BOOLS(&s->dma, &s->attention, &s->ready);
	s->log = log;
	if (s->fill > sizeof s->fifo) s->fill = 0;
	if (s->waiting > 2) s->waiting = 0;
	if (s->doing > RESETS) s->doing = IDLE;
	if (s->phase > THINKS || (s->phase > MESSAGE_IN && s->phase < FREE)) enter(s, FREE);
	if (s->messageAt > sizeof s->message) s->messageAt = 0;
	if (s->packetAt >= sizeof s->packet) s->packetAt = 0;
	if (s->size > sizeof s->drive.buffer) s->size = 0;
	if (s->at >= s->size && s->phase == DATA_IN) s->at = 0;
	int64_t const most = now + 60 * (int64_t) CPU_HZ;
	if (s->due != INT64_MAX) s->due = stateClamp(s->due, now, most);
	if (s->chipDue != INT64_MAX) s->chipDue = stateClamp(s->chipDue, now, most);
	s->sectorAt = stateClamp(s->sectorAt, 0, most);
}

void scsiPump(struct Psx* p, struct Scsi* s, struct ScsiLink* l) {
	struct Dma* d = &p->dma;
	uint32_t moved = 0;
	bool const out = d->chcr[5] & 1;
	while (d->remaining[5]) {
		if (out) {
			if (!scsiWants(s)) break;
			if (!l->parts) l->part = dmaBoardRead(p, d->cursor[5]);
			scsiGive(s, p->cycles, (uint8_t) (l->part >> 8 * l->parts));
		} else {
			if (!scsiHas(s)) break;
			uint32_t const v = scsiTake(s, p->cycles);
			l->part = (l->parts ? l->part : 0) | v << 8 * l->parts;
		}
		// (a transfer that ends within a word leaves the rest of it)
		bool const ends = !s->counter;
		if (++l->parts < 4 && !ends) continue;
		l->parts = 0;
		if (!out) dmaBoardWrite(p, d->cursor[5], l->part);
		d->cursor[5] += d->chcr[5] & 2 ? -4 : 4;
		d->remaining[5]--;
		moved++;
	}
	if (moved && !d->remaining[5]) {
		if (d->chcr[5] & 0x600) d->madr[5] = d->cursor[5] & 0xFFFFFF;
		d->doneAt[5] = p->cycles + (int64_t) moved * 40;
		psxSchedule(p, d->doneAt[5]);
	}
	bool const irq = scsiIrq(s);
	if (irq && !l->irq) psxIrq(p, IRQ_LIGHTPEN);
	l->irq = irq;
	int64_t const next = scsiNext(s);
	if (next != INT64_MAX) psxSchedule(p, next);
}

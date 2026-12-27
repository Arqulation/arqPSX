/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_ATAPI_H
#define ARC_ATAPI_H
#include <stdbool.h>
#include <stdint.h>
#include "disc.h"

// An ATAPI CD-ROM drive, the only one on its cable. Its owner gives the time in CPU cycles.
struct Atapi {
	struct Disc* disc;
	struct Toc toc;
	bool scsi;          // it's on a SCSI bus
	bool log;           // its commands, to stderr
	const char* model;  // what IDENTIFY calls it, 40 characters; NULL: the 573's
	bool caches;        // it answers from what it has just read: some programs wait until it does
	int64_t sectorTime; // the CPU's cycles a sector takes
	int32_t keptFrom, keptTo;  // the sectors it still has (a board whose drive caches keeps them in its own state)
	uint32_t unit;      // how much of each sector a read gives (its command says, so it isn't in a state)
	bool changed;       // its firmware has been written
	uint8_t firmware[65536];  // as READ and WRITE BUFFER see it: only the drive's name in it is known, until a game updates it
	bool download;      // takes new firmware
	bool swapped;       // a disc has gone in since the last command
	uint8_t status, error, feature, reason, sector, head, control;
	uint16_t bytes;     // the byte count registers
	bool irq;           // its interrupt line
	int64_t due;        // when it's done with what it's at (0: nothing)
	uint8_t next;       // what it does then
	bool in;            // the data it holds goes to the computer
	uint32_t at, size;  // of the data in the buffer
	uint32_t left;      // bytes of the command's reply still to come after it
	uint32_t replyAt;
	uint8_t packet[12];
	uint8_t key, asc, ascq;       // the last command's sense
	int32_t lba;                  // a read's next sector
	int32_t audioAt, audioEnd;    // the sound playing, sectors
	uint32_t audioSample;         // samples into audioAt
	bool playing, paused;
	uint8_t audioStatus;          // as READ SUB-CHANNEL gives it
	uint8_t modeSelect[256];
	uint8_t reply[2048];          // a command's reply other than sectors
	uint8_t buffer[65536];
	uint8_t audio[2352 + 96];
	int32_t audioHeld;            // the sector in audio
};

void atapiInit(struct Atapi* d, struct Disc* disc);
// Another disc, or none, in the drive, which tells the program so
void atapiDisc(struct Atapi* d, struct Disc* disc);
void atapiReset(struct Atapi* d);
uint16_t atapiRead(struct Atapi* d, int64_t now, int port, bool controlBlock);
void atapiWrite(struct Atapi* d, int64_t now, int port, bool controlBlock, uint16_t v);
struct SaveState;
void atapiState(struct Atapi* d, struct SaveState* s, int64_t now);
// Whether it has data to give, and its next 16 bits
bool atapiHasData(const struct Atapi* d);
void atapiRun(struct Atapi* d, int64_t now);
// The same drive without its ATA side, for one on a SCSI bus: what it's called (28 characters), a command (false when
// it fails: its sense tells why) with the time its seek takes, and the next part of its reply, a sector or all of it, into the
// buffer (or how much it wants there, when `in` isn't set; atapiGiven says that it's in)
void atapiName(struct Atapi* d, const char* name);
bool atapiExecute(struct Atapi* d, const uint8_t* packet, int size, int64_t* seek);
uint32_t atapiPart(struct Atapi* d);
void atapiGiven(struct Atapi* d);
// Adds n samples of the sound it's playing, left and right
void atapiAudio(struct Atapi* d, int16_t* samples, int n);

#endif

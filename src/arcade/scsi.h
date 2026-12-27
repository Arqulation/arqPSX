/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_SCSI_H
#define ARC_SCSI_H
#include <stdbool.h>
#include <stdint.h>

#include "arcade/atapi.h"
#include "ata.h"

struct SaveState;
struct Psx;

// A hard disk on the bus, in the CD-ROM drive's place
struct ScsiDisk {
	uint32_t at, left;             // the next sector, and how many bytes the command still moves
	uint32_t arm;                  // where the last command left the heads
	uint8_t key, asc;              // the last command's sense
	bool sectors, in;              // it moves sectors, or a reply; to the computer
	struct AtaKept kept;           // what's been written
	// Not in the state:
	struct AtaDisk* file;
	bool changed;                  // since the board last looked
};

// Symbios' 53CF96 SCSI controller, with one drive on its bus. The times are in the CPU's cycles.
struct Scsi {
	uint32_t count, counter;       // the transfer's, as set and as it runs
	uint8_t fifo[16], fill;
	uint8_t commands[2], waiting;  // the command register, two deep
	uint8_t status, reasons, step; // its status, interrupt and sequence step registers
	uint8_t id, timeout, clocks, config[4];
	uint8_t doing;                 // what the chip is at
	uint8_t moves;                 // the phase that a transfer began in
	bool dma;                      // the command moves its data by DMA
	uint8_t phase, lines;          // the drive's (scsi.c), and what the bus shows of it
	bool attention, ready;         // ATN; the drive asks for, or has, a byte
	uint8_t message[8], messageAt, answer;
	uint8_t packet[12], packetAt;
	uint8_t result;
	uint32_t at, size;             // of the data in the drive's buffer
	int64_t due, chipDue, sectorAt;
	bool log;
	struct Atapi drive;
	uint8_t target;                // the drive's number on the bus
	struct ScsiDisk* disk;         // it's this, not the CD-ROM drive
};

// How a board has it wired to the CPU: its interrupt line, and the DMA's word under way
struct ScsiLink {
	bool irq;
	uint32_t part;
	uint8_t parts;
};

void scsiInit(struct Scsi* s, struct Disc* disc, int id);
// A hard disk instead
void scsiInitDisk(struct Scsi* s, struct ScsiDisk* disk, int id);
void scsiReset(struct Scsi* s);
uint8_t scsiRead(struct Scsi* s, int64_t now, int reg);
void scsiWrite(struct Scsi* s, int64_t now, int reg, uint8_t v);
void scsiRun(struct Scsi* s, int64_t now);
int64_t scsiNext(const struct Scsi* s);  // when it has something to do, INT64_MAX for never
bool scsiIrq(const struct Scsi* s);
// For the DMA: whether it has a byte to give or to take, and that byte
bool scsiHas(const struct Scsi* s);
uint8_t scsiTake(struct Scsi* s, int64_t now);
bool scsiWants(const struct Scsi* s);
void scsiGive(struct Scsi* s, int64_t now, uint8_t v);
// Moves what it has or wants on DMA channel 5, and passes its interrupt and its next event on
void scsiPump(struct Psx* p, struct Scsi* s, struct ScsiLink* l);
void scsiState(struct Scsi* s, struct SaveState* state, int64_t now);

#endif

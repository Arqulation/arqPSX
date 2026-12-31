/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#if defined(__aarch64__) && defined(__linux__)
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif
#include "psx.h"
#include "disc.h"
#include "pgxp/pgxp_main.h"
#include "pgxp/pgxp_mem.h"
#include "arcade/board.h"

static size_t psxBytes(void) {
	return (sizeof(struct Psx) + 4095) & ~(size_t) 4095;
}

// The state in shared memory where the recompiler can map RAM, the BIOS and the scratchpad into the
// guest's address space (PSX_FASTMEM=0 turns it off); otherwise plain memory.
static struct Psx* psxAlloc(void) {
#if defined(__aarch64__) && defined(__linux__)
	const char* fast = getenv("PSX_FASTMEM");
	int fd = fast && !strcmp(fast, "0") ? -1 : (int) syscall(SYS_memfd_create, "arq_psx", 1u /* MFD_CLOEXEC */);
	if (fd >= 0) {
		void* m = ftruncate(fd, (off_t) psxBytes()) ? MAP_FAILED : mmap(NULL, psxBytes(), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
		if (m != MAP_FAILED) {
			struct Psx* p = m;
			p->memFd = fd;
			return p;
		}
		close(fd);
	}
#endif
	void* m = NULL;
	struct Psx* p = posix_memalign(&m, 4096, psxBytes()) ? NULL : m;
	if (p) {
		memset(p, 0, psxBytes());
		p->memFd = -1;
	}
	return p;
}

void psxDestroy(struct Psx* p) {
#if defined(__aarch64__) && defined(__linux__)
	if (p->memFd >= 0) {
		int fd = p->memFd;
		munmap(p, psxBytes());
		close(fd);
		return;
	}
#endif
	free(p);
}

struct Psx* psxCreate(void) {
	// Discs read as the PlayStation reads them (Arqulators' disc.h)
	discSetPlayStation(true);
	struct Psx* p = psxAlloc();
	GTE_Init();
	PGXP_Init();
	p->rom = p->bios;
	p->romSize = BIOS_SIZE;
	p->logCd = getenv("PSX_CDLOG") != NULL;
	p->logDma = getenv("PSX_DMALOG") != NULL;
	p->logGpu = getenv("PSX_GPULOG") != NULL;
	p->ttyOut = getenv("PSX_TTY") != NULL;
	p->mode = psxMode(getenv("PSX_MODE"));
	// (PSX_GPU_WORKERS=2 or auto: two drawing threads, or the second only while the drawing holds the
	// emulation up)
	const char* workers = getenv("PSX_GPU_WORKERS");
	p->gpuWorkers = workers && !strcmp(workers, "2") ? 2 : workers && !strcmp(workers, "auto") ? 0 : 1;
	p->cdReadSpeed = p->cdSeekSpeed = 1;
	p->cpuClock = 100;
	p->ramMask = RAM_SIZE - 1;
	p->gp0Address = ~0u;
	p->lightpenLine = -1;
	const char* jit = getenv("PSX_JIT");
	if (jit && !strcmp(jit, "ops")) {
		jitCreateOps(p);
	} else if (!jit || strcmp(jit, "0")) {
		jitCreate(p);
	}
	return p;
}

void psxRam8(struct Psx* p, bool on) {
	psxRamMegabytes(p, on ? 8 : 2);
}

void psxBoardRom(struct Psx* p, const uint8_t* data, size_t size) {
	for (size_t i = 0; i < BOARD_ROM_SIZE; i += size) memcpy(p->boardRom + i, data, size < BOARD_ROM_SIZE - i ? size : BOARD_ROM_SIZE - i);
	p->rom = p->boardRom;
	p->romSize = p->boardTop ? BOARD_ROM_SIZE / 2 : BOARD_ROM_SIZE;
	jitRom(p);
}

void psxRamMegabytes(struct Psx* p, int megabytes) {
	p->ramMask = (uint32_t) megabytes * 1024 * 1024 - 1;
	memset(p->codePage, 0, sizeof p->codePage);
	jitRamSize(p);
}

// PGXP's modes from a list of words: memory (the GTE's values followed through moves, loads and stores),
// cpu (and through the CPU's arithmetic), cache (a vertex cache by screen position), perspective
// (perspective-correct textures), culling (the precise winding for NCLIP). Without memory or cpu, off.
void psxPgxp(const char* modes) {
	uint32_t m = 0;
	if (modes && strstr(modes, "memory")) m |= PGXP_MODE_MEMORY | PGXP_MODE_GTE;
	if (modes && strstr(modes, "cpu")) m |= PGXP_MODE_MEMORY | PGXP_MODE_GTE | PGXP_MODE_CPU;
	if (m && strstr(modes, "cache")) m |= PGXP_VERTEX_CACHE;
	if (m && strstr(modes, "perspective")) m |= PGXP_TEXTURE_CORRECTION;
	if (m && strstr(modes, "culling")) m |= PGXP_NCLIP_IMPL;
	PGXP_SetModes(m);
}

int psxMode(const char* name) {
	if (name && !strcasecmp(name, "exact")) return MODE_EXACT;
	if (name && !strcasecmp(name, "balanced")) return MODE_BALANCED;
	return MODE_FAST;
}

bool psxLoadBios(struct Psx* p, const char* path) {
	FILE* f = fopen(path, "rb");
	if (!f) {
		return false;
	}
	size_t n = fread(p->bios, 1, BIOS_SIZE, f);
	fclose(f);
	return n == BIOS_SIZE;
}

static void reset(struct Psx* p, bool keepsRam) {
	// Only our replacement ROM uses this marker. Select its browser/intro region
	// after the disc has established PAL/NTSC, preserving external BIOS bytes.
	if (!memcmp(p->bios + 0x108, "arqPSX open BIOS", 16)) p->bios[0x7ff50] = p->pal ? 'E' : 'A';
	cpuReset(p);
	jitFlush(p);
	GTE_Power();
	if (!keepsRam) memset(p->ram, 0, sizeof p->ram);
	memset(p->scratch, 0, sizeof p->scratch);
	memset(p->memControl, 0, sizeof p->memControl);
	p->ramSize = 0;
	p->iStat = p->iMask = 0;
	memset(&p->dma, 0, sizeof p->dma);
	p->dma.dpcr = 0x07654321;
	memset(p->timer, 0, sizeof p->timer);
	for (int i = 0; i < 3; i++) p->timer[i].mode = 0x400;  // (the IRQ line high: none asked)
	p->timersAt = p->cycles;
	p->timersDue = 0;
	gpuReset(p);
	spuReset(p);
	cdromReset(p);
	mdecReset(p);
	if (p->board) boardReset(p);
	p->sio.mode = p->sio.control = p->sio.baud = 0;
	p->sio.txPending = p->sio.txBusy = p->sio.rxAvail = p->sio.irq = false;
	p->sio.dsrAt = p->sio.dsrUntil = 0;
	sioPowerPads(p);
	p->nextEvent = p->cycles;
}
void psxReset(struct Psx* p) {
	reset(p, false);
}

void psxSchedule(struct Psx* p, int64_t at) {
	if (at < p->nextEvent) {
		p->nextEvent = at;
	}
}

void psxIrq(struct Psx* p, int irq) {
	p->iStat |= 1 << irq;
	psxSchedule(p, p->cycles);
}

// Brings everything besides the CPU up to the CPU's cycle; each part schedules its next event.
#ifndef EVENT_GAP_FAST
#define EVENT_GAP_FAST 32768
#endif
void psxEvents(struct Psx* p) {
	p->eventCount++;
	p->nextEvent = p->cycles + (p->mode == MODE_FAST ? EVENT_GAP_FAST : 4096);
	if (p->lightpenAt) {
		if (p->cycles >= p->lightpenAt) {
			p->lightpenAt = 0;
			psxIrq(p, IRQ_LIGHTPEN);
		} else {
			psxSchedule(p, p->lightpenAt);
		}
	}
	if (p->board) boardRun(p);
	gpuRun(p);
	dmaRun(p);
	// (the timers count the time between in one step, unless timer 1 follows the vblank, which
	// changes whether it counts without catching up)
	if (p->cycles >= p->timersDue || (p->timer[1].mode & 1)) timersRun(p);
	else psxSchedule(p, p->timersEvent);
	sioRun(p);
	cdromRun(p);
	spuRun(p);
}

static void forgetLoops(struct Psx* p);

void psxRunFrame(struct Psx* p) {
	// (every frame, as each does while frames are run again from states: run-ahead then changes nothing)
	if (p->mode != MODE_EXACT) forgetLoops(p);
	if (p->board && boardExpired(p)) reset(p, p->sys10);  // (System 10's games leave word there for after it)
	cheatApply(p);
	jitClaimFaults(p);
	p->gpu.frameDone = false;
	p->frameStart = p->cycles;
	gpuFrameStarts(p);
	int64_t limit = p->cycles + CPU_HZ / 10;
	while (!p->gpu.frameDone && p->cycles < limit) {
		int64_t until = p->nextEvent;
		cpuRun(p, until > p->cycles ? until : p->cycles + 1);
	}
	p->frames++;
}

// A PS-X EXE copied in once the BIOS reaches the shell, as the shell itself would load it.
bool psxLoadExe(struct Psx* p, const uint8_t* data, size_t size) {
	if (size < 0x800 || memcmp(data, "PS-X EXE", 8)) {
		return false;
	}
	uint32_t pc, gp, dest, length, sp, spSize;
	memcpy(&pc, data + 0x10, 4);
	memcpy(&gp, data + 0x14, 4);
	memcpy(&dest, data + 0x18, 4);
	memcpy(&length, data + 0x1C, 4);
	memcpy(&sp, data + 0x30, 4);
	memcpy(&spSize, data + 0x34, 4);
	if (length > size - 0x800) {
		length = size - 0x800;
	}
	for (uint32_t i = 0; i < length; i++) {
		p->ram[(dest + i) & p->ramMask] = data[0x800 + i];
	}
	jitFlush(p);
	p->cpu.pc = pc;
	p->cpu.next = pc + 4;
	p->cpu.r[28] = gp;
	// One that names no stack gets the one a disc's program gets when its SYSTEM.CNF names none
	// (0x801FFF00). The BIOS's own at this point isn't for it: the open BIOS's is in the scratchpad,
	// which DMA can't reach.
	p->cpu.r[29] = p->cpu.r[30] = sp ? sp + spSize : 0x801FFF00;
	p->exe = NULL;
	return true;
}

// A save state: "APSX", the version, then each part's state. Version 2 adds the CD's audio lock and
// mute at the end, version 3 whether the CD's queued response waits for a command's, version 4 how long
// the SPU's IRQ has left; older states still load, with what they lack as at power-on.
enum { STATE_VERSION = 4 };

// Loading keeps the recompiled code that still holds: the instruction cache's lines the state changes
// count as changed, and code from RAM it changes goes.
static void cpuState(struct Psx* p, struct SaveState* s) {
	struct Cpu* c = &p->cpu;
	if (!s->load || !s->data) {
		// (the line counts are the recompiler's own and saved as zeros, so a state is the same
		// whether or not it was loaded before)
		size_t at = s->pos;
		STATE(s, *c);
		if (s->data) {
			memset(s->data + at + offsetof(struct Cpu, icacheGen), 0, sizeof c->icacheGen);
			memset(s->data + at + offsetof(struct Cpu, icacheChanges), 0, sizeof c->icacheChanges);
			// (when a multiply or a GTE command was done says nothing once it is, and hangs on where the
			// recompiler cut its blocks)
			if (c->muldivDone <= p->cycles) memset(s->data + at + offsetof(struct Cpu, muldivDone), 0, sizeof c->muldivDone);
			if (c->gteDone <= p->cycles) memset(s->data + at + offsetof(struct Cpu, gteDone), 0, sizeof c->gteDone);
		}
		return;
	}
	const uint8_t* icache = s->data + s->pos + offsetof(struct Cpu, icache);
	uint32_t gen[256];
	memcpy(gen, c->icacheGen, sizeof gen);
	for (int line = 0; line < 256; line++) {
		size_t at = (size_t) line * sizeof c->icache[0] * 4;
		if (memcmp((const uint8_t*) c->icache + at, icache + at, sizeof c->icache[0] * 4)) gen[line]++;
	}
	uint32_t changes = c->icacheChanges + 1;
	STATE(s, *c);
	memcpy(c->icacheGen, gen, sizeof gen);
	c->icacheChanges = changes;
}

static void ramState(struct Psx* p, struct SaveState* s) {
	enum { PIECE = 1 << CODE_SHIFT };
	if (s->load && s->data) {
		const uint8_t* ram = s->data + s->pos;
		for (uint32_t at = 0; at <= p->ramMask; at += PIECE) {
			if (!p->codePage[at / PIECE] || !memcmp(p->ram + at, ram + at, PIECE)) continue;
			for (uint32_t w = at; w < at + PIECE; w += 4) {
				if (memcmp(p->ram + w, ram + w, 4)) {
					p->dmaWriting = true;
					psxCodeWrite(p, w);
					p->dmaWriting = false;
				}
			}
		}
	}
	stateBytes(s, p->ram, p->ramMask + 1);
}

// What the Fast and Balanced modes' waiting-loop skips have seen (gpuPollSkip's reads, the recompiler's
// loops) isn't in a state, so a state loaded forgets it, and so does each frame as it begins: a run from a
// state then goes on as the one that saved it does, however that one went on before (run-ahead, rewind,
// netplay's rollbacks).
static void forgetLoops(struct Psx* p) {
	memset(p->poll, 0, sizeof p->poll);
	for (int w = 0; w < 2; w++) {
		for (int i = 0; i < 4; i++) p->poll[w][i].at = INT64_MIN / 2;
	}
	memset(p->pollNext, 0, sizeof p->pollNext);
	p->skipPc = 0;
	p->skipAt = INT64_MIN / 2;
	jitForgetLoops(p);
}

// After a state is put back: the machine's own cycles and registers in range (see psx.h), then the
// CPU's, the DMA's, the timers' and the ports'. The cycle count stays below 2^60 (34,000 years), so
// no cycle a part works out from it overflows; nothing waits past the next event's gap.
static __attribute__((cold)) void psxLoaded(struct Psx* p) {
	p->cycles = stateClamp(p->cycles, 0, (int64_t) 1 << 60);
	stateCycle(&p->nextEvent, p->cycles, EVENT_GAP_FAST);
	if (p->dmaSteal > 200) p->dmaSteal = 200;
	p->iStat &= 0x7FF;
	p->iMask &= 0x7FF;
	stateCycle(&p->frameStart, p->cycles, 0);
	stateCycle(&p->lightpenAt, p->cycles, (int64_t) 1 << 40);
	STATE_BOOLS(&p->vblank, &p->hretrace);
	cpuLoaded(p);
	dmaLoaded(p);
	timersLoaded(p);
	sioLoaded(p);
}

static void psxState(struct Psx* p, struct SaveState* s) {
	char magic[4] = "APSX";
	uint32_t version = STATE_VERSION;
	if (s->data) {
		if (s->load || p->replayed) forgetLoops(p);
	}
	STATE(s, magic);
	STATE(s, version);
	cpuState(p, s);
	s->cyclesAt = s->pos;
	STATE(s, p->cycles);
	STATE(s, p->dmaSteal);
	STATE(s, p->nextEvent);
	ramState(p, s);
	STATE(s, p->scratch);
	STATE(s, p->memControl);
	STATE(s, p->ramSize);
	STATE(s, p->cacheControl);
	STATE(s, p->iStat);
	STATE(s, p->iMask);
	STATE(s, p->dma);
	STATE(s, p->timer);
	// (version 1 kept bit 10, the timers' IRQ lines, low: they go back high, none asked)
	if (s->load && s->data && s->version == 1) for (int i = 0; i < 3; i++) p->timer[i].mode |= 0x400;
	STATE(s, p->timersAt);
	p->timersDue = 0;
	STATE(s, p->vblank);
	STATE(s, p->hretrace);
	STATE(s, p->frames);
	STATE(s, p->frameStart);
	STATE(s, p->lightpenAt);
	// The pads' kinds, and which cards and multitaps are in, stay as they are plugged in
	struct Pad* pads[8];
	bool kinds[8][7], card[2], tap[2];
	for (int i = 0; i < 2; i++) {
		pads[i * 4] = &p->sio.pad[i];
		for (int k = 0; k < 3; k++) pads[i * 4 + k + 1] = &p->sio.tap[i].pad[k];
		card[i] = p->sio.card[i].present;
		tap[i] = p->sio.tap[i].on;
	}
	for (int i = 0; i < 8; i++) {
		kinds[i][0] = pads[i]->dualShock;
		kinds[i][1] = pads[i]->mouse;
		kinds[i][2] = pads[i]->negcon;
		kinds[i][3] = pads[i]->gun;
		kinds[i][4] = pads[i]->justifier;
		kinds[i][5] = pads[i]->dualAnalog;
		kinds[i][6] = pads[i]->jogcon;
	}
	STATE(s, p->sio);
	for (int i = 0; i < 8; i++) {
		pads[i]->dualShock = kinds[i][0];
		pads[i]->mouse = kinds[i][1];
		pads[i]->negcon = kinds[i][2];
		pads[i]->gun = kinds[i][3];
		pads[i]->justifier = kinds[i][4];
		pads[i]->dualAnalog = kinds[i][5];
		pads[i]->jogcon = kinds[i][6];
	}
	for (int i = 0; i < 2; i++) {
		p->sio.card[i].present = card[i];
		p->sio.tap[i].on = tap[i];
	}
	if (s->load && s->data) psxLoaded(p);
	gteState(s);
	gpuState(p, s);
	spuState(s);
	cdromState(s);
	mdecState(p, s);
	cdromState2(s);
	spuState2(p, s);
	if (p->board) boardState(p, s);
}

// The layout a state of that version has: its size, and where its parts are.
static struct SaveState stateLayout(struct Psx* p, uint32_t version, bool narrow) {
	struct SaveState s = { .version = version == STATE_VERSION ? 0 : version, .narrow = narrow };
	psxState(p, &s);
	return s;
}

size_t psxStateSize(struct Psx* p) {
	return stateLayout(p, STATE_VERSION, false).pos;
}

// The layout of the state at data, by the version it says (pos 0: not a state this core loads). Every
// build saves the same one, but until 1.4.1 a 32-bit build's GPU part was 12 bytes shorter; the size
// can't tell them apart, as what the libretro core adds after a state is 12 bytes too.
static struct SaveState stateLayoutAt(struct Psx* p, const void* data, size_t size) {
	struct SaveState none = { 0 };
	uint32_t version;
	if (size < 8 || memcmp(data, "APSX", 4)) return none;
	memcpy(&version, (const uint8_t*) data + 4, 4);
	if (version < 1 || version > STATE_VERSION) return none;
	struct SaveState wide = stateLayout(p, version, false), narrow = stateLayout(p, version, true);
	if (size < narrow.pos) return none;
	const uint8_t* gpu = (const uint8_t*) data + wide.gpuAt;
	int64_t cycles;
	memcpy(&cycles, (const uint8_t*) data + wide.cyclesAt, sizeof cycles);
	if (size < wide.pos || (!gpuStateIs(gpu, size - wide.gpuAt, false, cycles) && gpuStateIs(gpu, size - wide.gpuAt, true, cycles))) return narrow;
	return wide;
}

size_t psxStateSizeAt(struct Psx* p, const void* data, size_t size) {
	return stateLayoutAt(p, data, size).pos;
}

bool psxSaveState(struct Psx* p, void* data, size_t size) {
	if (size < psxStateSize(p)) return false;
	struct SaveState s = { .data = data };
	psxState(p, &s);
	// PGXP's values aren't in a state: while frames are run again from states, they're kept beside the last
	if (p->replayed && PGXP_enabled()) {
		PGXP_Keep();
		p->pgxpKeptAt = p->cycles;
	}
	return true;
}

bool psxLoadState(struct Psx* p, const void* data, size_t size) {
	struct SaveState s = stateLayoutAt(p, data, size);
	if (!s.pos || size != s.pos) return false;
	s.data = (uint8_t*) data;
	s.pos = 0;
	s.load = true;
	psxState(p, &s);
	if (p->replayed && PGXP_enabled() && p->cycles == p->pgxpKeptAt) PGXP_Restore();
	return true;
}

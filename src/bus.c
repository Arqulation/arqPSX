/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdio.h>
#include <string.h>
#include "psx.h"
#include "arcade/board.h"

// Physical memory map; the CPU's segments mirror it. Wait states per Mednafen. Byte and halfword
// stores reach I/O registers with the CPU register's whole value, as the I/O bus carries it all
// (ps1-tests io-access-bitwidth on hardware).

static inline uint32_t physical(uint32_t address) {
	static const uint32_t mask[8] = { 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0x7FFFFFFF, 0x1FFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF };
	return address & mask[address >> 29];
}

static uint32_t ioReadInner(struct Psx* p, uint32_t a, int size);

// An arcade board's expansion bus: 16 bits wide, a word taking two goes at it
static __attribute__((noinline, cold)) uint32_t boardRead(struct Psx* p, uint32_t a, int size) {
	if (p->cycles >= p->nextEvent) psxEvents(p);
	p->ioReads++;
	p->cycles += size == 4 ? 14 : 7;
	p->boardLanes = size == 1 ? (uint8_t) (1 << (a & 1)) : 3;
	if (size == 4) return boardIn(p, a) | (uint32_t) boardIn(p, a + 2) << 16;
	uint32_t const v = boardIn(p, a & ~1u);
	return a & 1 ? v >> 8 : v;
}

static __attribute__((noinline, cold)) void boardWrite(struct Psx* p, uint32_t a, uint32_t v, int size) {
	if (p->cycles >= p->nextEvent) psxEvents(p);
	if (size == 4) {
		boardOut(p, a, (uint16_t) v, 0xFFFF);
		boardOut(p, a + 2, (uint16_t) (v >> 16), 0xFFFF);
	} else if (size == 2) {
		boardOut(p, a, (uint16_t) v, 0xFFFF);
	} else {
		boardOut(p, a & ~1u, (uint16_t) ((v & 0xFF) << (a & 1) * 8), (uint16_t) (0xFF << (a & 1) * 8));
	}
}

static uint32_t ioRead(struct Psx* p, uint32_t a, int size) {
	uint32_t v = ioReadInner(p, a, size);
	p->ioReads++;
	if (p->traceIo > 0) {
		p->traceIo--;
		fprintf(stderr, "io r%d %08x = %08x pc %08x at %lld sr %x\n", size * 8, a, v, p->cpu.pc, (long long) (p->cycles - p->frameStart), p->cpu.sr & 0xFF);
	}
	return v;
}

static uint32_t ioReadInner(struct Psx* p, uint32_t a, int size) {
	if (p->cycles >= p->nextEvent) {
		psxEvents(p);
	}
	if (a >= 0x1F801C00 && a < 0x1F802000) {
		p->cycles += size == 4 ? 36 : 16;
		uint32_t v = spuRead(p, a & ~1u);
		if (size == 4) {
			v |= (uint32_t) spuRead(p, (a & ~1u) + 2) << 16;
		}
		return a & 1 ? v >> 8 : v;
	}
	if (a >= 0x1F801800 && a < 0x1F801810) {
		p->cycles += size == 1 ? 6 : size == 2 ? 12 : 24;
		uint32_t v = cdromRead(p, a & 3);
		if (size > 1) {
			v |= (uint32_t) cdromRead(p, a & 3) << 8;
		}
		if (size > 2) {
			v |= (uint32_t) cdromRead(p, a & 3) << 16 | (uint32_t) cdromRead(p, a & 3) << 24;
		}
		return v;
	}
	p->cycles++;
	uint32_t shift = (a & 3) * 8;
	if (a >= 0x1F801810 && a < 0x1F801818) {
		return gpuRead(p, a & ~3u) >> shift;
	}
	if (a >= 0x1F801820 && a < 0x1F801828) {
		return mdecRead(p, a & ~3u) >> shift;
	}
	if (a >= 0x1F801000 && a < 0x1F801024) {
		static const uint32_t fixed[9] = { 0x1F000000, 0x1F000000 };
		return (p->memControl[(a & 0x3F) >> 2] | fixed[(a & 0x3F) >> 2]) >> shift;
	}
	if (a >= 0x1F801060 && a < 0x1F801064) {
		return p->ramSize >> shift;
	}
	if (a >= 0x1F801040 && a < 0x1F801060) {
		return sioRead(p, a, size);
	}
	if (a >= 0x1F801070 && a < 0x1F801078) {
		// The upper half reads as 0x1F80 (Mednafen's irq.cpp; the BIOS keeps whole words of it).
		return ((uint32_t) (a & 4 ? p->iMask : p->iStat) | 0x1F800000) >> shift;
	}
	if (a >= 0x1F801080 && a < 0x1F801100) {
		return dmaRead(p, a & ~3u) >> shift;
	}
	if (a >= 0x1F801100 && a < 0x1F801140) {
		return timerRead(p, a & ~3u) >> shift;
	}
	if (a >= 0x1F802000) {
		return 0xFFFFFFFF;
	}
	return 0;
}

static void ioWrite(struct Psx* p, uint32_t a, uint32_t v, int size) {
	if (p->traceIo > 0) {
		p->traceIo--;
		fprintf(stderr, "io w%d %08x = %08x pc %08x at %lld sr %x\n", size * 8, a, v, p->cpu.pc, (long long) (p->cycles - p->frameStart), p->cpu.sr & 0xFF);
	}
	if (p->cycles >= p->nextEvent) {
		psxEvents(p);
	}
	if (a >= 0x1F801C00 && a < 0x1F802000) {
		spuWrite(p, a & ~1u, v);
		if (size == 4) {
			spuWrite(p, (a & ~1u) + 2, v >> 16);
		}
		return;
	}
	if (a >= 0x1F801800 && a < 0x1F801810) {
		// (an 8-bit port: wider stores reach it as bytes, all at the same address)
		for (int i = 0; i < size; i++) cdromWrite(p, a & 3, v >> i * 8);
		return;
	}
	uint32_t shift = (a & 3) * 8;
	if (a >= 0x1F801810 && a < 0x1F801818) {
		gpuWrite(p, a & ~3u, v << shift);
	} else if (a >= 0x1F801820 && a < 0x1F801828) {
		mdecWrite(p, a & ~3u, v << shift);
	} else if (a >= 0x1F801000 && a < 0x1F801024) {
		// Memory control: Mednafen's masks and fixed bits
		static const uint32_t mask[9] = { 0x00FFFFFF, 0x00FFFFFF, 0xFFFFFFFF, 0x2F1FFFFF, 0xFFFFFFFF, 0x2F1FFFFF, 0x2F1FFFFF, 0xFFFFFFFF, 0x0003FFFF };
		p->memControl[(a & 0x3F) >> 2] = (v << shift) & mask[(a & 0x3F) >> 2];
	} else if (a >= 0x1F801060 && a < 0x1F801064) {
		p->ramSize = v << shift;
	} else if (a >= 0x1F801040 && a < 0x1F801060) {
		sioWrite(p, a, v, size);
	} else if (a >= 0x1F801070 && a < 0x1F801078) {
		if (a & 4) {
			p->iMask = (v << shift) & 0x7FF;
		} else {
			p->iStat &= v << shift;
		}
		if (p->cycles + 1 < p->nextEvent) {
			p->nextEvent = p->cycles + 1;
		}
	} else if (a >= 0x1F801080 && a < 0x1F801100) {
		dmaWrite(p, a & ~3u, v << shift);
	} else if (a >= 0x1F801100 && a < 0x1F801140) {
		timerWrite(p, a & ~3u, v << shift);
	} else if (a >= 0x1F802000 && a < 0x1F802100) {
		if (a == 0x1F802023 || a == 0x1F802080) {
			// DUART / PCSX debug output
		}
	}
}

uint32_t busRead32(struct Psx* p, uint32_t address) {
	uint32_t a = physical(address);
	if (a < 0x800000) {
		p->cycles += 3;
		uint32_t v;
		memcpy(&v, p->ram + (a & p->ramMask), 4);
		return v;
	}
	if (a - 0x1FC00000 < p->romSize) {
		uint32_t v;
		memcpy(&v, p->rom + (a - 0x1FC00000), 4);
		return v;
	}
	if (a >= 0x1F801000 && a < 0x1F803000) {
		return ioRead(p, a, 4);
	}
	if (a == 0xFFFE0130) {
		return p->cpu.biu;
	}
	if (a >= 0x1F000000 && a < 0x1F800000) {
		if (p->board) return boardRead(p, a, 4);
		return 0xFFFFFFFF;
	}
	if (p->boardHigh && a >= 0x1FA00000 && a < 0x1FC00000) return boardRead(p, a, 4);
	return 0;
}

uint16_t busRead16(struct Psx* p, uint32_t address) {
	uint32_t a = physical(address);
	if (a < 0x800000) {
		p->cycles += 3;
		uint16_t v;
		memcpy(&v, p->ram + (a & p->ramMask), 2);
		return v;
	}
	if (a - 0x1FC00000 < p->romSize) {
		uint16_t v;
		memcpy(&v, p->rom + (a - 0x1FC00000), 2);
		return v;
	}
	if (a >= 0x1F801000 && a < 0x1F803000) {
		return ioRead(p, a, 2);
	}
	if (a >= 0x1F000000 && a < 0x1F800000) {
		if (p->board) return boardRead(p, a, 2);
		return 0xFFFF;
	}
	if (p->boardHigh && a >= 0x1FA00000 && a < 0x1FC00000) return boardRead(p, a, 2);
	return 0;
}

uint8_t busRead8(struct Psx* p, uint32_t address) {
	uint32_t a = physical(address);
	if (a < 0x800000) {
		p->cycles += 3;
		return p->ram[a & p->ramMask];
	}
	if (a - 0x1FC00000 < p->romSize) {
		return p->rom[a - 0x1FC00000];
	}
	if (a >= 0x1F801000 && a < 0x1F803000) {
		return ioRead(p, a, 1);
	}
	if (a >= 0x1F000000 && a < 0x1F800000) {
		if (p->board) return boardRead(p, a, 1);
		return 0xFF;
	}
	if (p->boardHigh && a >= 0x1FA00000 && a < 0x1FC00000) return boardRead(p, a, 1);
	return 0;
}

void busWrite32(struct Psx* p, uint32_t address, uint32_t value) {
	uint32_t a = physical(address);
	if (p->watch && (a & 0x1FFFFC) == p->watch && a < 0x800000) fprintf(stderr, "cpu write %08x = %08x pc %08x frame %u\n", address, value, p->cpu.pc, p->frames);
	if (a < 0x800000) {
		memcpy(p->ram + (a & p->ramMask), &value, 4);
		psxCodeWrite(p, a);
	} else if (a >= 0x1F801000 && a < 0x1F803000) {
		ioWrite(p, a, value, 4);
	} else if (p->board && ((a >= 0x1F000000 && a < 0x1F800000) || (p->boardHigh && a >= 0x1FA00000 && a < 0x1FC00000))) {
		boardWrite(p, a, value, 4);
	} else if (a == 0xFFFE0130) {
		uint32_t old = p->cpu.biu;
		p->cpu.biu = value & ~0x440u;
		if ((old ^ p->cpu.biu) & 0x800) {
			for (int i = 0; i < 1024; i++) {
				p->cpu.icache[i].tag |= 2;
			}
			for (int i = 0; i < 256; i++) {
				p->cpu.icacheGen[i]++;
			}
			p->cpu.icacheChanges++;
		}
	}
}

void busWrite16(struct Psx* p, uint32_t address, uint32_t value) {
	uint32_t a = physical(address);
	if (p->watch && (a & 0x1FFFFC) == p->watch && a < 0x800000) fprintf(stderr, "cpu write16 %08x = %08x pc %08x frame %u\n", address, value, p->cpu.pc, p->frames);
	if (a < 0x800000) {
		uint16_t h = value;
		memcpy(p->ram + (a & p->ramMask), &h, 2);
		psxCodeWrite(p, a);
	} else if (a >= 0x1F801000 && a < 0x1F803000) {
		ioWrite(p, a, value, 2);
	} else if (p->board && ((a >= 0x1F000000 && a < 0x1F800000) || (p->boardHigh && a >= 0x1FA00000 && a < 0x1FC00000))) {
		boardWrite(p, a, value, 2);
	}
}

void busWrite8(struct Psx* p, uint32_t address, uint32_t value) {
	uint32_t a = physical(address);
	if (p->watch && (a & 0x1FFFFC) == p->watch && a < 0x800000) fprintf(stderr, "cpu write8 %08x = %08x pc %08x frame %u\n", address, value, p->cpu.pc, p->frames);
	if (a < 0x800000) {
		p->ram[a & p->ramMask] = value;
		psxCodeWrite(p, a);
	} else if (a >= 0x1F801000 && a < 0x1F803000) {
		ioWrite(p, a, value, 1);
	} else if (p->board && ((a >= 0x1F000000 && a < 0x1F800000) || (p->boardHigh && a >= 0x1FA00000 && a < 0x1FC00000))) {
		boardWrite(p, a, value, 1);
	}
}

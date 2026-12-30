/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
// The interpreter's loop for a host that gives no memory for code: what cpuStep does, to the cycle, in every
// mode. The instruction cache is kept decoded, so an instruction goes straight to its code, and what only an
// event or a device can change (an interrupt, the caches isolated, the next event) is looked at after those
// alone. Included by cpu.c.
//
// Most of cpuStep's work is the load in flight and the cycles it hides, so each instruction is there three
// times (cpu-loop-ops.h): CLEAN, with no load in flight and nothing hidden: a cycle and its result; LOADED,
// right after a load; and HIDING, after that until the hidden cycles run out. What none of them does (stores
// to devices, exceptions, coprocessor 0) is left to executeInstr, before anything has changed.

enum { CLEAN_WAY, LOADED_WAY, HIDING_WAY };

#define KINDS(X) \
	X(Slow) X(Miss) X(Uncached) X(Line) X(Nop) X(Sll) X(Srl) X(Sra) X(Sllv) X(Srlv) X(Srav) \
	X(Addu) X(Subu) X(And) X(Or) X(Xor) X(Nor) \
	X(Slt) X(Sltu) X(Add) X(Sub) X(Addiu) X(Addi) X(Slti) X(Sltiu) X(Andi) X(Ori) X(Xori) X(Lui) \
	X(Mfhi) X(Mflo) X(Mthi) X(Mtlo) X(Mult) X(Multu) X(Div) X(Divu) \
	X(J) X(Jal) X(Jr) X(Jalr) X(Beq) X(Bne) X(Blez) X(Bgtz) X(Bltz) X(Bgez) \
	X(JBack) X(BeqBack) X(BneBack) X(BlezBack) X(BgtzBack) X(BltzBack) X(BgezBack) \
	X(Lb) X(Lbu) X(Lh) X(Lhu) X(Lw) X(Lwl) X(Lwr) X(Sb) X(Sh) X(Sw) X(Swl) X(Swr) \
	X(Gte) X(Mfc2) X(Cfc2) X(Mtc2) X(Ctc2) X(Lwc2) X(Swc2)

#define KIND_NAME(name) K_##name,
enum { KINDS(KIND_NAME) KIND_COUNT };
#undef KIND_NAME

// What instr is, and the registers whose hidden loads it ends (uses in executeInstr).
static int decodeKind(uint32_t instr, uint32_t* used) {
	uint32_t const rs = 1u << (instr >> 21 & 31), rt = 1u << (instr >> 16 & 31), rd = 1u << (instr >> 11 & 31);
	static const uint8_t special[64] = {
		[0x00] = K_Sll, [0x02] = K_Srl, [0x03] = K_Sra, [0x04] = K_Sllv, [0x06] = K_Srlv, [0x07] = K_Srav,
		[0x08] = K_Jr, [0x09] = K_Jalr, [0x10] = K_Mfhi, [0x11] = K_Mthi, [0x12] = K_Mflo, [0x13] = K_Mtlo,
		[0x18] = K_Mult, [0x19] = K_Multu, [0x1A] = K_Div, [0x1B] = K_Divu, [0x20] = K_Add, [0x21] = K_Addu,
		[0x22] = K_Sub, [0x23] = K_Subu, [0x24] = K_And, [0x25] = K_Or, [0x26] = K_Xor, [0x27] = K_Nor,
		[0x2A] = K_Slt, [0x2B] = K_Sltu
	};
	static const uint8_t plain[64] = {
		[0x02] = K_J, [0x03] = K_Jal, [0x04] = K_Beq, [0x05] = K_Bne, [0x06] = K_Blez, [0x07] = K_Bgtz,
		[0x08] = K_Addi, [0x09] = K_Addiu, [0x0A] = K_Slti, [0x0B] = K_Sltiu, [0x0C] = K_Andi, [0x0D] = K_Ori,
		[0x0E] = K_Xori, [0x0F] = K_Lui, [0x20] = K_Lb, [0x21] = K_Lh, [0x22] = K_Lwl, [0x23] = K_Lw, [0x24] = K_Lbu,
		[0x25] = K_Lhu, [0x26] = K_Lwr, [0x28] = K_Sb, [0x29] = K_Sh, [0x2A] = K_Swl, [0x2B] = K_Sw, [0x2E] = K_Swr,
		[0x32] = K_Lwc2, [0x3A] = K_Swc2
	};
	int const op = instr >> 26, fn = instr & 63;
	int kind = plain[op];
	*used = 0;
	switch (op) {
	case 0x00:
		kind = special[fn];
		*used = fn < 0x04 ? rt | rd : fn >= 0x18 && fn <= 0x1B ? rs | rt : fn == 0x10 || fn == 0x12 ? rd : fn == 0x11 || fn == 0x13 ? rs :
		        fn == 0x08 || fn == 0x09 ? rs | rd : rs | rt | rd;
		// (a result for r0 is dropped; an ADD or SUB may still overflow)
		if (rd == 1 && kind >= K_Sll && kind <= K_Sltu) kind = K_Nop;
		if (rd == 1 && (kind == K_Add || kind == K_Sub)) kind = K_Slow;
		break;
	case 0x01:
		// (the ones that link are rare)
		kind = (instr >> 16 & 0x1E) == 0x10 ? K_Slow : instr >> 16 & 1 ? K_Bgez : K_Bltz;
		*used = rs;
		break;
	case 0x03: *used = 1u << 31; break;
	case 0x04: case 0x05: *used = rs | rt; break;
	case 0x06: case 0x07: *used = rs; break;
	case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x0E:
		*used = rs | rt;
		if (rt == 1) kind = kind == K_Addi ? K_Slow : K_Nop;
		break;
	case 0x0F:
		*used = rt;
		if (rt == 1) kind = K_Nop;
		break;
	case 0x12:
		if (instr & 0x02000000) {
			kind = K_Gte;
		} else {
			static const uint8_t moves[8] = { [0] = K_Mfc2, [2] = K_Cfc2, [4] = K_Mtc2, [6] = K_Ctc2 };
			int const from = instr >> 21 & 31;
			kind = from < 8 ? moves[from] : K_Slow;
		}
		break;
	case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25: case 0x26: case 0x32: case 0x3A: *used = rs; break;
	case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2E: *used = rs | rt; break;
	}
	*used &= ~1u;
	return kind;
}

// (a jump in another's delay slot goes from where that one went: cpuStep's too)
static inline bool isJump(int kind) {
	return kind >= K_J && kind <= K_BgezBack;
}

// (one a little way back, which may be a loop waiting: cpu-laps.h)
static inline int jumpBack(int kind) {
	return kind == K_J ? K_JBack : kind >= K_Beq && kind <= K_Bgez ? kind - K_Beq + K_BeqBack : kind;
}

// Where the line at address is kept: its page and which of its words are there say which way (one entered in the
// middle isn't all there, and is kept beside the whole one).
static inline struct DecodedLine* keptLine(struct Psx* p, uint32_t address, uint32_t there) {
	return &p->decoded[((address >> 12) ^ (there ^ 15)) % DECODED_WAYS][address >> 4 & 255];
}

// The words of the line at address at, those of them that are there (~0: a line with no code).
static void decodeWords(struct DecodedLine* l, uint32_t at, uint32_t there, const uint32_t* words, bool uncached,
                        const int32_t (*ways)[3]) {
	l->at = at + 1;
	memcpy(l->words, words, sizeof l->words);
	if (!l->at) return;
	struct Decoded* d = l->op;
	bool jumped = false;
	for (uint32_t i = 0; i < 6; i++, d++) {
		uint32_t used = 0, pc = at + i * 4;
		int kind = K_Line;
		if (i < 4) {
			uint32_t const instr = words[i];
			// (cpuStep looks for the BIOS's shell at 0x80030000, as it does for a line that can't be filled)
			kind = (there >> i & 1) && pc != 0x80030000 ? decodeKind(instr, &used) : K_Miss;
			bool const jump = isJump(kind);
			if (jump && jumped) kind = K_Slow;
			jumped = jump;
			d->instr = instr;
			d->rs = instr >> 21 & 31;
			d->rt = instr >> 16 & 31;
			d->rd = instr >> 11 & 31;
			switch (kind) {
			case K_Sll: case K_Srl: case K_Sra: d->value = instr >> 6 & 31; break;
			case K_Andi: case K_Ori: case K_Xori: d->value = instr & 0xFFFF; break;
			case K_Lui: d->value = instr << 16; break;
			case K_J: case K_Jal: d->value = ((pc + 4) & 0xF0000000) | (instr & 0x3FFFFFF) << 2; break;
			case K_Beq: case K_Bne: case K_Blez: case K_Bgtz: case K_Bltz: case K_Bgez:
				d->value = pc + 4 + ((uint32_t) (int32_t) (int16_t) instr << 2);
				break;
			default: d->value = (uint32_t) (int32_t) (int16_t) instr; break;
			}
			if (jump && pc - d->value < 1024) kind = jumpBack(kind);
		}
		d->pc = pc;
		d->keeps = ~used;
		d->kind = (uint8_t) kind;
		memcpy(d->way, ways[uncached && i < 4 ? K_Uncached : kind], sizeof d->way);
	}
}

// Line number line of the instruction cache, as it is now: decoded, unless it's kept from before.
static void decodeLine(struct Psx* p, int line, const int32_t (*ways)[3]) {
	struct Cpu* c = &p->cpu;
	uint32_t const at = c->icache[line * 4].tag & ~0xFu, physical = at & 0x1FFFFFFF;
	uint32_t there = 0, words[4];
	for (uint32_t i = 0; i < 4; i++) {
		there |= (uint32_t) (c->icache[line * 4 + i].tag == at + i * 4) << i;
		words[i] = c->icache[line * 4 + i].data;
	}
	struct DecodedLine* l = keptLine(p, at, there);
	p->lines[line] = l;
	p->decodedGen[line] = c->icacheGen[line];
	if (l->at == at + 1 && !memcmp(l->words, words, sizeof words)) return;
	// (a tag can be made up with the caches isolated: only where programs run from, others being cpuStep's)
	decodeWords(l, psxCode(p, physical) ? at : ~0u, there, words, false, ways);
}

// The lines that have changed since.
static __attribute__((noinline)) void decodeChanged(struct Psx* p, const int32_t (*ways)[3]) {
	struct Cpu* c = &p->cpu;
	uint32_t const changes = c->icacheChanges - p->decodedChanges;
	p->decodedChanges = c->icacheChanges;
	if (changes == 1) {
		// Mostly it's the line just filled, for the instruction before or the one to come; when every line
		// changed (the caches turned on or off), the one opposite has too
		int const lines[2] = { (c->pc - 4) >> 4 & 255, c->pc >> 4 & 255 };
		for (int i = 0; i < 2; i++) {
			int const line = lines[i], opposite = line ^ 128;
			if (p->decodedGen[line] == c->icacheGen[line]) continue;
			if (p->decodedGen[opposite] != c->icacheGen[opposite]) break;
			decodeLine(p, line, ways);
			return;
		}
	}
	for (int i = 0; i < 256; i++) {
		if (p->decodedGen[i] != c->icacheGen[i]) decodeLine(p, i, ways);
	}
}

// The line with pc in it after fetch's miss there, but for the load whose hiding that ends: cost is the cycles it
// took to fill (0 when it was there, only not decoded). NULL, with nothing done, when it's cpuStep's to run.
static __attribute__((noinline)) struct DecodedLine* fillLine(struct Psx* p, uint32_t pc, int* cost,
                                                              const int32_t (*ways)[3]) {
	struct Cpu* c = &p->cpu;
	int const line = pc >> 4 & 255, first = pc >> 2 & 3;
	uint32_t const at = pc & ~0xFu, physical = pc & 0x1FFFFFFF;
	*cost = 0;
	if ((pc & 3) || pc == 0x80030000) return NULL;
	if (c->icache[line * 4 + first].tag == pc) {
		decodeLine(p, line, ways);
		return p->lines[line]->at ? p->lines[line] : NULL;
	}
	const uint8_t* memory = psxCode(p, physical);
	if (!memory) return NULL;
	uint32_t words[4];
	memcpy(words, memory - first * 4, sizeof words);
	if (pc >= 0xA0000000 || !(c->biu & 0x800)) {
		// Uncached: the BIOS's in its ROM, mostly (RAM could change under it)
		if (physical < 0x800000) return NULL;
		struct DecodedLine* const l = &p->uncached[pc >> 4 & 63];
		if (l->at != at + 1 || memcmp(l->words, words, sizeof words)) decodeWords(l, at, 15, words, true, ways);
		return l;
	}
	*cost = 3 + 4 - first;
	for (int i = 0; i < 4; i++) {
		c->icache[line * 4 + i].tag = at | (uint32_t) i << 2 | (i < first ? 2 : 0);
		if (i >= first) c->icache[line * 4 + i].data = words[i];
	}
	c->icacheGen[line]++;
	c->icacheChanges++;
	p->decodedChanges++;
	// (mostly it's been here before)
	struct DecodedLine* const kept = keptLine(p, at, 15u >> first << first);
	uint32_t other = kept->at ^ (at + 1);
	for (int i = first; i < 4; i++) other |= kept->words[i] ^ words[i];
	if (__builtin_expect(other, 0)) {
		decodeLine(p, line, ways);
	} else {
		p->lines[line] = kept;
		p->decodedGen[line] = c->icacheGen[line];
	}
	return p->lines[line];
}

// Where a pointer into RAM or the scratchpad goes, or NULL for anywhere else.
static inline uint8_t* plainMemory(struct Psx* p, uint32_t a) {
	if (__builtin_expect((a ^ 0x80000000) < 0x800000, 1)) return p->ram + (a & p->ramMask);
	if (a < 0x800000 || a - 0xA0000000 < 0x800000) return p->ram + (a & 0x7FFFFF & p->ramMask);
	return NULL;
}

// Whether a is one of the devices' registers, for a load (their time, and what they hand back, is the bus's).
static inline bool deviceRegister(uint32_t a) {
	return (a & 0x1FFFF000) == 0x1F801000 && a < 0xC0000000;
}

// Which of the registers have cycles hidden, a bit each; and the others' counts zeroed again.
static inline uint32_t hiddenBits(const struct Cpu* c) {
	uint32_t bits = 0;
	for (int i = 0; i < 4; i++) {
		uint64_t v;
		memcpy(&v, c->absorb + i * 8, 8);
		if (!v) continue;
		v = (((v & 0x7F7F7F7F7F7F7F7Full) + 0x7F7F7F7F7F7F7F7Full) | v) >> 7 & 0x0101010101010101ull;
		bits |= (uint32_t) (v * 0x0102040810204080ull >> 56) << i * 8;
	}
	return bits;
}

static inline void hiddenStore(struct Cpu* c, uint32_t bits) {
	for (int i = 0; i < 4; i++) {
		uint64_t v = (bits >> i * 8 & 0xFF) * 0x0101010101010101ull & 0x8040201008040201ull, have;
		v = ((v + 0x7F7F7F7F7F7F7F7Full) | v) >> 7 & 0x0101010101010101ull;
		memcpy(&have, c->absorb + i * 8, 8);
		have &= v * 0xFF;
		memcpy(c->absorb + i * 8, &have, 8);
	}
}

// Whether the loop can run the CPU as it's set: not with the debugging aids, PGXP or another CPU clock.
static inline bool plainRun(const struct Psx* p) {
	return p->cpuClock == 100 && !p->pcRing && !p->ttyOut && !p->watch && !PGXP_GetModes();
}

#include "cpu-laps.h"

// Whether pc is in the BIOS's ROM where it's run uncached.
static inline bool uncachedRom(const struct Psx* p, uint32_t pc) {
	return pc - 0xBFC00000 < p->romSize;
}

// Lines with nothing in them, for the loop to stay out of the cached ones.
static struct DecodedLine noLine;
static struct DecodedLine* noLines[256];

// With rom only while the CPU runs the ROM uncached: the blocks have the rest (jit/ops/backend.c).
static __attribute__((noinline)) void cpuLoop(struct Psx* p, int64_t until, bool rom) {
#define KIND_WAYS(name) { &&clean##name - &&cleanSlow, &&loaded##name - &&cleanSlow, &&hiding##name - &&cleanSlow },
	static const int32_t ways[KIND_COUNT][3] = { KINDS(KIND_WAYS) };
#undef KIND_WAYS
	struct Cpu* const c = &p->cpu;
	struct DecodedLine* const* const lines = rom ? noLines : p->lines;
	// A place that isn't decoded, for a jump to go to, and the instruction after it
	struct Decoded away[2] = { 0 };
	memcpy(away[0].way, ways[K_Miss], sizeof away[0].way);
	memcpy(away[1].way, ways[K_Miss], sizeof away[1].way);
	// The instruction being run, the one after it, and the last delay slot
	struct Decoded *op, *next, *slot;
	// (hidden: the registers with cycles in absorb, whatever it says of the others; which: absorbWhich)
	uint32_t hidden, which, loadReg, loadValue;
	int64_t cycles, limit;

	for (int i = 0; rom && !noLines[255] && i < 256; i++) noLines[i] = &noLine;

again:
	p->laps.to = 1;
	if (p->cycles >= until) return;
	if (p->cycles >= p->nextEvent) psxEvents(p);
	if (rom && !uncachedRom(p, c->pc)) return;
	limit = p->nextEvent < until ? p->nextEvent : until;
	cycles = p->cycles;
	// (a delay slot too: slot tells one by the jump before it, which the loop has to have run)
	if (cycles >= limit || irqPending(p) || (c->sr & 0x10000) || c->branched || c->next != c->pc + 4) {
		cpuStep(p);
		goto again;
	}
	if (p->decodedChanges != c->icacheChanges) decodeChanged(p, ways);

#define FIND(result, address) do { \
		uint32_t const to = (address); \
		struct DecodedLine* const line = lines[to >> 4 & 255]; \
		if (__builtin_expect(line->at == (to & ~0xCu) + 1, 1)) { \
			result = &line->op[to >> 2 & 3]; \
		} else { \
			away[0].pc = to; \
			away[1].pc = to + 4; \
			result = away; \
		} \
	} while (0)

	FIND(op, c->pc);
	slot = NULL;
	next = op + 1;
	hidden = hiddenBits(c);
	which = c->absorbWhich;
	loadReg = c->ldReg;
	loadValue = c->ldValue;
	goto *(&&cleanSlow + op->way[loadReg == NO_LOAD ? HIDING_WAY : LOADED_WAY]);

	// Out of the loop before op: with no load in flight, or one
leaveNone:
	loadReg = NO_LOAD;
leave:
#define STATE_BACK do { \
		c->pc = op->pc; \
		c->next = next->pc; \
		c->absorbWhich = (uint8_t) which; \
		c->ldReg = loadReg; \
		c->ldValue = loadValue; \
		hiddenStore(c, hidden); \
		p->cycles = cycles; \
	} while (0)
	STATE_BACK;
	c->branched = slot == op;
	goto again;
	// Everything cpuStep does for op, from the fetch on, or from after it
stepNone:
	loadReg = NO_LOAD;
step:
	STATE_BACK;
	c->branched = slot == op;
	cpuStep(p);
	goto again;
	// After a load from a device, which may have changed what comes when
afterDevice:
	limit = p->nextEvent < until ? p->nextEvent : until;
	if (cycles >= limit || irqPending(p)) goto leave;
	goto *(&&cleanSlow + op->way[LOADED_WAY]);
slowNone:
	loadReg = NO_LOAD;
slow:
	STATE_BACK;
	c->inDelay = slot == op;
	c->branched = false;
	if (c->absorb[which]) c->absorb[which]--;
	else p->cycles++;
	executeInstr(p, op->pc, op->instr);
	goto again;

	// Back at a loop's jump to where it begins, as often as laps wanted: op's its delay slot
lap:
	hiddenStore(c, hidden);
	cycles += lapSkip(p, op->pc, next->pc, which, &loadValue, cycles, limit);
	goto *(&&cleanSlow + op->way[HIDING_WAY]);

#define WAY CLEAN_WAY
#define L(name) clean##name
#include "cpu-loop-ops.h"
#undef L
#undef WAY
#define WAY LOADED_WAY
#define L(name) loaded##name
#include "cpu-loop-ops.h"
#undef L
#undef WAY
#define WAY HIDING_WAY
#define L(name) hiding##name
#include "cpu-loop-ops.h"
#undef L
#undef WAY
#undef FIND
#undef STATE_BACK
}
#undef KINDS

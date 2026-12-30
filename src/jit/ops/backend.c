/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
// The interpreter's blocks for the Fast and Balanced modes: jit.c's blocks as rows of small operations
// worked out once, which one function runs, each going straight on to the next. Finding blocks, linking
// them, dropping them when their RAM is written, waiting loops and what's left to cpuJitExecute are the
// recompiler's, and so is the timing: what runs here goes as it does with the recompiler, to the cycle.
//
// The guest's registers and the load in flight stay in the CPU's struct. An instruction that comes while a
// load is in flight runs first, reading its registers as they were, and COMMIT after it lands the load.
#include "../../jit-internal.h"

struct Op {
	const void* run;
	uint8_t a, b, c;
	uint8_t count;  // cycles the instructions up to here take, not counted yet
	uint32_t imm;   // (an operation that can leave its fast path: its Slow in the top half, so many operations on)
};

// An instruction's way through the interpreter, after the block's operations.
struct SlowOp {
	const void* run;
	uint8_t delay, load, commit, count;
	uint32_t instr, pc;
	uint32_t branch;  // in a delay slot: the branch before, when it's decided after the slot (0: cpu.next has it)
	int32_t back;     // where it goes on, in operations from here
};
enum { SLOW_OPS = (sizeof(struct SlowOp) + sizeof(struct Op) - 1) / sizeof(struct Op) };

#define CONDITIONS(X) \
	X(BEQ, r[op->a] == r[op->b]) X(BNE, r[op->a] != r[op->b]) X(BLEZ, (int32_t) r[op->a] <= 0) \
	X(BGTZ, (int32_t) r[op->a] > 0) X(BLTZ, (int32_t) r[op->a] < 0) X(BGEZ, (int32_t) r[op->a] >= 0)
#define ALU_REG(X) \
	X(ADDU, s + t) X(SUBU, s - t) X(AND, s & t) X(OR, s | t) X(XOR, s ^ t) X(NOR, ~(s | t)) \
	X(SLT, (int32_t) s < (int32_t) t) X(SLTU, s < t) \
	X(SLLV, t << (s & 31)) X(SRLV, t >> (s & 31)) X(SRAV, (uint32_t) ((int32_t) t >> (s & 31)))
#define ALU_IMM(X) \
	X(ADDIU, s + op->imm) X(SLTI, (int32_t) s < (int32_t) op->imm) X(SLTIU, s < op->imm) X(ANDI, s & op->imm) \
	X(ORI, s | op->imm) X(XORI, s ^ op->imm) X(SLL, s << op->imm) X(SRL, s >> op->imm) X(SRA, (uint32_t) ((int32_t) s >> op->imm))
#define LOADS(X) X(LB, int8_t, 1) X(LH, int16_t, 2) X(LW, uint32_t, 4) X(LBU, uint8_t, 1) X(LHU, uint16_t, 2)
#define STORES(X) X(SB, uint8_t, 1) X(SH, uint16_t, 2) X(SW, uint32_t, 4)
#define OTHERS(X) \
	X(ENTER) X(NONE) X(CYCLES) X(JUMP) X(COMMIT) X(SET) X(ADD) X(SUB) X(ADDI) X(MFHI) X(WAIT) X(MTHI) X(MULT) X(MULTU) X(DIV) \
	X(LWL) X(LWR) X(SWL) X(SWR) X(LWC2) X(SWC2) X(GTE) X(MFC2) X(CFC2) X(MTC2) X(CTC2) \
	X(HELPER) X(SLOW) X(NEXT) X(JALR) X(BNEXT) X(BNEXT_ROUND) X(BNEXT_FAR) X(IDLE) X(ROUND) X(EXIT) X(FAR) X(JR) X(DISPATCH) X(LEAVE)

enum {
#define X(N, ...) OP_##N, OP_##N##_ROUND, OP_NEXT_##N,
	CONDITIONS(X)
#undef X
#define X(N, ...) OP_##N,
	ALU_REG(X)
	ALU_IMM(X)
	STORES(X)
#undef X
#define X(N, ...) OP_##N, OP_##N##_LATE,
	LOADS(X)
#undef X
#define X(N) OP_##N,
	OTHERS(X)
#undef X
	OPS
};

static const void* const* labels;

// Where the branch at pc goes on to after its delay slot, from the registers as they are now.
static uint32_t branchTo(const uint32_t* r, uint32_t pc, uint32_t instr) {
	int op = instr >> 26, rt = instr >> 16 & 31;
	int32_t s = (int32_t) r[instr >> 21 & 31];
	bool taken;
	switch (op) {
	case 0x02: case 0x03: return ((pc + 4) & 0xF0000000) | (instr & 0x3FFFFFF) << 2;
	case 0x04: taken = (uint32_t) s == r[rt]; break;
	case 0x05: taken = (uint32_t) s != r[rt]; break;
	case 0x06: taken = s <= 0; break;
	case 0x07: taken = s > 0; break;
	default: taken = rt & 1 ? s >= 0 : s < 0; break;
	}
	return taken ? pc + 4 + ((uint32_t) (int32_t) (int16_t) instr << 2) : pc + 8;
}

// Lands the load in flight unless the instruction just run wrote its register.
static inline void commit(struct Cpu* c, uint32_t written) {
	uint32_t reg = c->ldReg;
	if (reg == NO_LOAD) return;
	if (reg && reg != written) c->r[reg] = c->ldValue;
	c->ldReg = NO_LOAD;
}

#ifdef __clang__
#define RUNNER __attribute__((noinline))
#else
// (each operation keeps a jump of its own)
#define RUNNER __attribute__((noinline, noclone, optimize("no-gcse", "no-crossjumping")))
#endif

// Runs operations from entry until they leave. Without a machine it only says where each kind is.
static RUNNER void run(struct Psx* p, int64_t until, uint8_t* entry) {
	static const void* const at[OPS] = {
#define X(N, ...) &&N, &&N##_ROUND, &&NEXT_##N,
		CONDITIONS(X)
#undef X
#define X(N, ...) &&N,
		ALU_REG(X)
		ALU_IMM(X)
		STORES(X)
#undef X
#define X(N, ...) &&N, &&N##_LATE,
		LOADS(X)
#undef X
#define X(N) &&N,
		OTHERS(X)
#undef X
	};
	if (!p) {
		labels = at;
		return;
	}
	struct Cpu* const c = &p->cpu;
	uint32_t* const r = c->r;
	struct Jit* const j = p->jit;
	uint32_t const ramMask = p->ramMask;
	const struct Op* op = (const struct Op*) (const void*) entry;
	// The limit (the next event or until, whichever is first) and the cycles left to it
	int64_t limit;
	int32_t left;
	uint32_t pc;

#define GO() goto *op->run
#define NEXT_OP() do { op++; GO(); } while (0)
#define RARE(x) __builtin_expect(!!(x), 0)
#define COUNT() (left -= op->count)
#define NOW() (limit - left)
#define CYCLES_OUT() (p->cycles = NOW())
#define CYCLES_IN() (left = (int32_t) (limit - p->cycles))
#define LIMIT() do { \
		limit = p->nextEvent < until ? p->nextEvent : until; \
		if (limit - p->cycles > 1 << 30) limit = p->cycles + (1 << 30); \
		CYCLES_IN(); \
	} while (0)
#define GO_SLOW() do { op += op->imm >> 16; GO(); } while (0)
	LIMIT();
	GO();

	// On to the next block: x is an EXIT and what follows it, the block it's linked to (NULL: not yet)
#define TAKE(x) do { \
		const struct Op* const e = (x); \
		if (RARE(left <= 0) || RARE(!e[1].run)) { op = e; goto unlinked; } \
		op = (const struct Op*) e[1].run + e->a; \
		GO(); \
	} while (0)
EXIT:
	COUNT();
	TAKE(op);
unlinked:
	c->pc = op->imm;
	c->next = op->imm + 4;
	c->branched = false;
	CYCLES_OUT();
	if (left <= 0) return;
	{
		struct Block* b = &j->blocks[op[1].imm];
		op = (const struct Op*) (const void*) jitLink(p, &b->link[op->b], op->imm);
	}
	LIMIT();
	GO();
FAR:
	COUNT();
	pc = op->imm;
	goto look;
JR:
	COUNT();
	pc = c->next;
look:
	if (left > 0) {
		const struct Block* b = j->table[(pc >> 2) & (TABLE_SIZE - 1)];
		if (b && b->pc == pc && !(c->sr & 0x10000)) {
			op = (const struct Op*) (const void*) b->body[GENERIC] + op->a;
			GO();
		}
	}
	c->pc = pc;
	c->next = pc + 4;
	c->branched = false;
LEAVE:
	CYCLES_OUT();
	return;
DISPATCH:
	if (left > 0 && !c->branched && !(c->sr & 0x10000)) {
		const struct Block* b = j->table[(c->pc >> 2) & (TABLE_SIZE - 1)];
		if (b && b->pc == c->pc) {
			op = (const struct Op*) (const void*) b->body[GENERIC];
			GO();
		}
	}
	goto LEAVE;

	// A block's branch after its delay slot: taken, on to the next operation, otherwise c on. With ROUND
	// what comes first is a loop's count of its times round.
#define X(N, taken) \
N: \
	COUNT(); \
	if (taken) TAKE(op + 1); \
	TAKE(op + op->c); \
N##_ROUND: \
	COUNT(); \
	if (taken) NEXT_OP(); \
	TAKE(op + op->c); \
NEXT_##N: /* before it: where it goes on to in cpu.next (c words on when it's taken) */ \
	c->next = (taken) ? op[1].imm : op->imm; \
	op += 2; \
	GO();
	CONDITIONS(X)
#undef X
BNEXT:
	COUNT();
	if (c->next == op->imm) TAKE(op + 1);
	TAKE(op + op->c);
BNEXT_ROUND:
	COUNT();
	if (c->next == op->imm) NEXT_OP();
	TAKE(op + op->c);
BNEXT_FAR:
	COUNT();
	op += c->next == op->imm ? 1 : op->c;
	GO();
NEXT:
	c->next = op->imm;
	NEXT_OP();
JALR: {
	uint32_t const to = r[op->a];
	if (op->b) r[op->b] = op->imm;
	c->next = to;
	NEXT_OP();
}
IDLE: {
	COUNT();
	struct Block* b = &j->blocks[op->imm];
	if (b->idle) {
		CYCLES_OUT();
		jitIdle(p, b, limit);
		CYCLES_IN();
	}
	NEXT_OP();
}
ROUND: {
	COUNT();
	struct Block* b = &j->blocks[op->imm];
	if (RARE(!(++b->loopTicks & 63))) {
		CYCLES_OUT();
		jitLoop(p, b);
		LIMIT();
	}
	NEXT_OP();
}

	// A block's first operation: with a load in flight its first instruction has a way of its own
ENTER:
	if (RARE(c->ldReg != NO_LOAD)) {
		op += op->imm;
		GO();
	}
	NEXT_OP();
NONE:
	NEXT_OP();
CYCLES:
	left -= (int32_t) op->imm;
	NEXT_OP();
JUMP:
	op += (int32_t) op->imm;
	GO();
COMMIT:
	commit(c, op->a);
	NEXT_OP();

#define X(N, result) \
N: { \
	uint32_t const s = r[op->b], t = r[op->c]; \
	r[op->a] = (result); \
	NEXT_OP(); \
}
	ALU_REG(X)
#undef X
#define X(N, result) \
N: { \
	uint32_t const s = r[op->b]; \
	r[op->a] = (result); \
	NEXT_OP(); \
}
	ALU_IMM(X)
#undef X
SET:
	r[op->a] = op->imm;
	NEXT_OP();
ADD: {
	int32_t v;
	if (RARE(__builtin_add_overflow((int32_t) r[op->b], (int32_t) r[op->c], &v))) GO_SLOW();
	r[op->a] = (uint32_t) v;
	NEXT_OP();
}
SUB: {
	int32_t v;
	if (RARE(__builtin_sub_overflow((int32_t) r[op->b], (int32_t) r[op->c], &v))) GO_SLOW();
	r[op->a] = (uint32_t) v;
	NEXT_OP();
}
ADDI: {
	int32_t v;
	if (RARE(__builtin_add_overflow((int32_t) r[op->b], (int32_t) (int16_t) op->imm, &v))) GO_SLOW();
	r[op->a] = (uint32_t) v;
	NEXT_OP();
}

	// The multiplier. (Its waits are the Balanced mode's.)
MFHI:
	COUNT();
	r[op->a] = r[op->b];
	NEXT_OP();
WAIT:
	COUNT();
	CYCLES_OUT();
	cpuJitWaitMuldiv(p);
	CYCLES_IN();
	NEXT_OP();
MTHI:
	COUNT();
	r[op->a] = r[op->b];
	NEXT_OP();
#define MULTIPLY(size, wide) do { \
		COUNT(); \
		c->muldivDone = NOW() + ((size) >> 11 ? (size) >> 20 ? 14 : 10 : 7); \
		uint64_t const v = (wide); \
		r[32] = (uint32_t) (v >> 32); \
		r[33] = (uint32_t) v; \
		NEXT_OP(); \
	} while (0)
MULT: {
	uint32_t const s = r[op->a], t = r[op->b], size = s ^ (uint32_t) ((int32_t) s >> 31);
	MULTIPLY(size, (uint64_t) ((int64_t) (int32_t) s * (int32_t) t));
}
MULTU: {
	uint32_t const s = r[op->a], t = r[op->b];
	MULTIPLY(s, (uint64_t) s * t);
}
DIV:
	COUNT();
	cpuJitDivide(p, r[op->a], r[op->b], op->c);
	c->muldivDone = NOW() + 37;
	NEXT_OP();

	// Memory: RAM (KUSEG, KSEG0 and KSEG1 below 8 MB), then the scratchpad; anything else is the interpreter's
// (KSEG0 first: it's where programs mostly are)
#define IS_RAM(a) (__builtin_expect(((a) ^ 0x80000000) < 0x800000, 1) || (a) < 0x800000 || (a) - 0xA0000000 < 0x800000)
#define IS_SCRATCH(a) (((a) & 0x7FFFFC00) == 0x1F800000 && (a) < 0xA0000000)
#define ADDRESS() (r[op->b] + (uint32_t) (int32_t) (int16_t) op->imm)
#define PLACE_READ(at, a, wait) \
	if (__builtin_expect(IS_RAM(a), 1)) { \
		at = p->ram + ((a) & ramMask); \
		left -= (wait); \
	} else if (IS_SCRATCH(a)) { \
		at = p->scratch + ((a) & 0x3FF); \
	} else { \
		GO_SLOW(); \
	}
#define PLACE_WRITE(at, a) \
	if (__builtin_expect(IS_RAM(a), 1)) { \
		uint32_t const o = (a) & ramMask; \
		if (RARE(p->codePage[o >> CODE_SHIFT])) GO_SLOW(); \
		at = p->ram + o; \
	} else if (IS_SCRATCH(a)) { \
		at = p->scratch + ((a) & 0x3FF); \
	} else { \
		GO_SLOW(); \
	}
#define X(N, type, width) \
N: { \
	uint32_t const a = ADDRESS(); \
	const uint8_t* at; \
	type v; \
	if (width > 1 && RARE(a & (width - 1))) GO_SLOW(); \
	PLACE_READ(at, a, 5) \
	memcpy(&v, at, width); \
	r[op->a] = (uint32_t) (int32_t) v; \
	NEXT_OP(); \
} \
N##_LATE: { \
	uint32_t const a = ADDRESS(); \
	const uint8_t* at; \
	type v; \
	if (width > 1 && RARE(a & (width - 1))) GO_SLOW(); \
	PLACE_READ(at, a, 5) \
	memcpy(&v, at, width); \
	commit(c, op->a); \
	c->ldValue = (uint32_t) (int32_t) v; \
	c->ldReg = op->a; \
	NEXT_OP(); \
}
	LOADS(X)
#undef X
#define X(N, type, width) \
N: { \
	uint32_t const a = ADDRESS(); \
	uint8_t* at; \
	type const v = (type) r[op->a]; \
	if (width > 1 && RARE(a & (width - 1))) GO_SLOW(); \
	PLACE_WRITE(at, a) \
	memcpy(at, &v, width); \
	NEXT_OP(); \
}
	STORES(X)
#undef X
#define UNALIGNED_LOAD(merge) do { \
		uint32_t const a = ADDRESS(), sh = (a & 3) * 8; \
		const uint8_t* at; \
		uint32_t w, v = c->ldReg == op->a ? c->ldValue : r[op->a]; \
		PLACE_READ(at, a & ~3u, 5) \
		memcpy(&w, at, 4); \
		commit(c, op->a); \
		c->ldValue = (merge); \
		c->ldReg = op->a; \
		NEXT_OP(); \
	} while (0)
LWL:
	UNALIGNED_LOAD((v & (0x00FFFFFFu >> sh)) | w << (24 - sh));
LWR:
	UNALIGNED_LOAD((v & ~(0xFFFFFFFFu >> sh)) | w >> sh);
#define UNALIGNED_STORE(merge) do { \
		uint32_t const a = ADDRESS(), sh = (a & 3) * 8, v = r[op->a]; \
		uint8_t* at; \
		uint32_t w; \
		PLACE_WRITE(at, a & ~3u) \
		memcpy(&w, at, 4); \
		w = (merge); \
		memcpy(at, &w, 4); \
		NEXT_OP(); \
	} while (0)
SWL:
	UNALIGNED_STORE((w & 0xFFFFFF00u << sh) | v >> (24 - sh));
SWR:
	UNALIGNED_STORE((w & 0x00FFFFFFu >> (24 - sh)) | v << sh);

	// The GTE, when it's usable (otherwise the interpreter raises the exception)
#define GTE_USABLE() do { \
		COUNT(); \
		if (RARE(!(c->sr & 0x40000000))) GO_SLOW(); \
	} while (0)
#define GTE_WAIT() do { \
		int64_t const wait = c->gteDone - NOW(); \
		if (wait > 0) left -= (int32_t) wait; \
	} while (0)
GTE:
	GTE_USABLE();
	GTE_WAIT();
	c->gteDone = NOW() + ((GteCommand*) op[1].run)(op[1].imm);
	op += 2;
	GO();
#define FROM_GTE(read) do { \
		GTE_USABLE(); \
		commit(c, op->a); \
		int64_t const wait = c->gteDone - NOW(); \
		c->ldAbsorb = (uint8_t) (wait > 0 ? wait : 0); \
		if (wait > 0) left -= (int32_t) wait; \
		c->ldValue = read(op->b); \
		c->ldReg = op->a; \
		NEXT_OP(); \
	} while (0)
MFC2:
	FROM_GTE(GTE_ReadDR);
CFC2:
	FROM_GTE(GTE_ReadCR);
MTC2:
	GTE_USABLE();
	GTE_WAIT();
	GTE_WriteDR(op->b, r[op->a]);
	NEXT_OP();
CTC2:
	GTE_USABLE();
	GTE_WAIT();
	GTE_WriteCR(op->b, r[op->a]);
	NEXT_OP();
LWC2: {
	GTE_USABLE();
	uint32_t const a = ADDRESS();
	const uint8_t* at;
	uint32_t v;
	if (RARE(a & 3)) GO_SLOW();
	PLACE_READ(at, a, 4)
	memcpy(&v, at, 4);
	GTE_WAIT();
	GTE_WriteDR(op->a, v);
	NEXT_OP();
}
SWC2: {
	GTE_USABLE();
	uint32_t const a = ADDRESS();
	uint8_t* at;
	if (RARE(a & 3)) GO_SLOW();
	PLACE_WRITE(at, a)
	GTE_WAIT();
	uint32_t const v = GTE_ReadDR(op->a);
	memcpy(at, &v, 4);
	NEXT_OP();
}

	// An instruction through the interpreter; the block leaves if it has to
HELPER:
	COUNT();
	CYCLES_OUT();
	if (cpuJitExecute(p, op[1].imm, op->imm, op->a)) return;
	LIMIT();
	op += 2;
	GO();
SLOW: {
	const struct SlowOp* const s = (const struct SlowOp*) (const void*) op;
	if (s->branch) c->next = branchTo(r, s->pc - 4, s->branch);
	left -= s->count;
	CYCLES_OUT();
	if ((s->load ? cpuJitLoad : cpuJitExecute)(p, s->pc, s->instr, s->delay)) return;
	if (s->commit) commit(c, 0);
	LIMIT();
	left += s->count;
	op += s->back;
	GO();
}
}

struct Row {
	struct Op *start, *p, *end;
	struct Jit* j;
	struct Block* b;
	int cycles;  // those the operations so far haven't counted
	bool late;   // the block's branch is decided after its delay slot
	bool inl[BLOCK_MAX];
	struct { struct Op* from; struct SlowOp op; struct Op* back; } slow[BLOCK_MAX + 2];
	int slows;
};

static struct Op* put(struct Row* w, int kind, int a, int b, int c, uint32_t imm) {
	struct Op* op = w->p++;
	*op = (struct Op) { labels[kind], (uint8_t) a, (uint8_t) b, (uint8_t) c, 0, imm };
	return op;
}

// The core's cycles at its clock, at least one (jit-compile.h's stClocked).
static int clocked(const struct Row* w, int cycles) {
	if (!cycles || w->j->clock == 100) return cycles;
	cycles = (cycles * 100 + w->j->clock / 2) / w->j->clock;
	return cycles < 1 ? 1 : cycles;
}

// The next operation counts the cycles so far.
static uint8_t counted(struct Row* w) {
	int cycles = clocked(w, w->cycles);
	w->cycles = 0;
	if (cycles > 255) {
		put(w, OP_CYCLES, 0, 0, 0, (uint32_t) cycles);
		return 0;
	}
	return (uint8_t) cycles;
}

// The operation from can go through the interpreter instead, for the block's instruction i.
static void slowFor(struct Row* w, struct Op* from, int i, bool commits) {
	struct Block* b = w->b;
	uint32_t instr = b->words[i];
	int op = instr >> 26;
	bool delay = b->delay && i == b->count - 1;
	struct SlowOp s = { labels[OP_SLOW], delay, op >= 0x20 && op <= 0x25 && op != 0x22, commits, (uint8_t) clocked(w, w->cycles), instr,
	                    b->pc + 4 * (uint32_t) i, delay && w->late ? b->words[i - 1] : 0, 0 };
	w->slow[w->slows].from = from;
	w->slow[w->slows].op = s;
	w->slow[w->slows++].back = w->p;
}

static void putAlu(struct Row* w, int i) {
	uint32_t instr = w->b->words[i], imm = (uint32_t) (int32_t) (int16_t) instr;
	int op = instr >> 26, rs = instr >> 21 & 31, rt = instr >> 16 & 31, rd = instr >> 11 & 31, fn = instr & 63;
	if (op == 0) {
		static const uint8_t regs[64] = { [0x04] = OP_SLLV, [0x06] = OP_SRLV, [0x07] = OP_SRAV, [0x21] = OP_ADDU, [0x23] = OP_SUBU,
			[0x24] = OP_AND, [0x25] = OP_OR, [0x26] = OP_XOR, [0x27] = OP_NOR, [0x2A] = OP_SLT, [0x2B] = OP_SLTU };
		uint8_t count;
		struct Op* o;
		switch (fn) {
		case 0x00: case 0x02: case 0x03:
			if (rd) put(w, fn == 0 ? OP_SLL : fn == 2 ? OP_SRL : OP_SRA, rd, rt, 0, instr >> 6 & 31);
			return;
		case 0x10: case 0x12:
			count = counted(w);
			if (w->b->balanced) {
				put(w, OP_WAIT, 0, 0, 0, 0)->count = count;
				count = 0;
			}
			if (rd) put(w, OP_MFHI, rd, fn == 0x10 ? 32 : 33, 0, 0)->count = count;
			else if (count) put(w, OP_CYCLES, 0, 0, 0, count);
			return;
		case 0x11: case 0x13:
			count = counted(w);
			put(w, OP_MTHI, fn == 0x11 ? 32 : 33, rs, 0, 0)->count = count;
			return;
		case 0x18: case 0x19:
			count = counted(w);
			put(w, fn == 0x18 ? OP_MULT : OP_MULTU, rs, rt, 0, 0)->count = count;
			return;
		case 0x1A: case 0x1B:
			count = counted(w);
			put(w, OP_DIV, rs, rt, fn == 0x1A, 0)->count = count;
			return;
		case 0x20: case 0x22:
			// (to register 0 it still traps: its sum goes where no load in flight does)
			o = put(w, fn == 0x20 ? OP_ADD : OP_SUB, rd ? rd : 34, rs, rt, 0);
			slowFor(w, o, i, false);
			return;
		default:
			if (rd) put(w, regs[fn], rd, rs, rt, 0);
			return;
		}
	}
	if (op == 0x08) {
		slowFor(w, put(w, OP_ADDI, rt ? rt : 34, rs, 0, imm & 0xFFFF), i, false);
		return;
	}
	if (!rt) return;
	static const uint8_t imms[8] = { 0, OP_ADDIU, OP_SLTI, OP_SLTIU, OP_ANDI, OP_ORI, OP_XORI, OP_SET };
	if (op == 0x0F) imm <<= 16;
	else if (op >= 0x0C) imm &= 0xFFFF;
	put(w, imms[op - 0x08], rt, rs, 0, imm);
}

static void putGte(struct Row* w, int i) {
	uint32_t instr = w->b->words[i];
	int rs = instr >> 21 & 31, rt = instr >> 16 & 31, rd = instr >> 11 & 31;
	uint8_t count = counted(w);
	struct Op* o;
	if (instr & 0x02000000) {
		o = put(w, OP_GTE, 0, 0, 0, 0);
		struct Op* f = put(w, OP_NONE, 0, 0, 0, instr);
		f->run = (const void*) GTE_CommandFunction(instr);
	} else {
		o = put(w, rs == 0 ? OP_MFC2 : rs == 2 ? OP_CFC2 : rs == 4 ? OP_MTC2 : OP_CTC2, rt, rd, 0, 0);
	}
	o->count = count;
	slowFor(w, o, i, false);
}

static void putMemory(struct Row* w, int i, bool immediate) {
	static const uint8_t kinds[0x40] = { [0x20] = OP_LB, [0x21] = OP_LH, [0x22] = OP_LWL, [0x23] = OP_LW, [0x24] = OP_LBU, [0x25] = OP_LHU,
		[0x26] = OP_LWR, [0x28] = OP_SB, [0x29] = OP_SH, [0x2A] = OP_SWL, [0x2B] = OP_SW, [0x2E] = OP_SWR, [0x32] = OP_LWC2, [0x3A] = OP_SWC2 };
	uint32_t instr = w->b->words[i];
	int op = instr >> 26, rs = instr >> 21 & 31, rt = instr >> 16 & 31, k = kinds[op];
	bool load = op >= 0x20 && op <= 0x25 && op != 0x22;
	uint8_t count = readsCycles(instr) ? counted(w) : 0;
	if (load && !immediate) k++;
	if (immediate && !rt) rt = 34;
	struct Op* o = put(w, k, rt, rs, 0, instr & 0xFFFF);
	o->count = count;
	slowFor(w, o, i, immediate);
}

static void putHelper(struct Row* w, int i, bool delay) {
	uint8_t count = counted(w);
	put(w, OP_HELPER, delay, 0, 0, w->b->words[i])->count = count;
	put(w, OP_NONE, 0, 0, 0, w->b->pc + 4 * (uint32_t) i);
}

static int condition(uint32_t instr) {
	int op = instr >> 26;
	return op == 0x04 ? OP_BEQ : op == 0x05 ? OP_BNE : op == 0x06 ? OP_BLEZ : op == 0x07 ? OP_BGTZ : instr >> 16 & 1 ? OP_BGEZ : OP_BLTZ;
}

// The branch before its delay slot: the link, and where it goes on to unless that's decided after the slot.
static void putBranch(struct Row* w, int i) {
	uint32_t instr = w->b->words[i], pc = w->b->pc + 4 * (uint32_t) i, after = pc + 8;
	int op = instr >> 26, rs = instr >> 21 & 31, rt = instr >> 16 & 31;
	if (op == 0) {
		put(w, OP_JALR, rs, (instr & 63) == 0x09 ? instr >> 11 & 31 : 0, 0, after);
		return;
	}
	if (op == 0x02 || op == 0x03) {
		if (op == 0x03) put(w, OP_SET, 31, 0, 0, after);
		if (!w->late) put(w, OP_NEXT, 0, 0, 0, branchTo(w->b->words, pc, instr));
		return;
	}
	if (w->late) return;
	put(w, condition(instr) + 2, rs, rt, 0, after);
	put(w, OP_NONE, 0, 0, 0, pc + 4 + ((uint32_t) (int32_t) (int16_t) instr << 2));
	if (op == 0x01 && (rt & 0x1E) == 0x10) put(w, OP_SET, 31, 0, 0, after);
}

// On to pc through the block's link s, or through the table with far (skip: no load is in flight, so not
// through the next block's ENTER).
static void putExit(struct Row* w, int s, uint32_t pc, int skip, bool far, uint8_t count) {
	struct Op* o = put(w, far ? OP_FAR : OP_EXIT, skip, s, 0, pc);
	o->count = count;
	if (far) return;
	struct Op* to = put(w, OP_NONE, 0, 0, 0, (uint32_t) (w->b - w->j->blocks));
	to->run = NULL;
	w->b->exitSite[s] = (uint8_t*) o;
}

static void putEnd(struct Row* w, int skip, bool far) {
	struct Block* b = w->b;
	uint32_t index = (uint32_t) (b - w->j->blocks);
	uint8_t count = counted(w);
	if (!b->delay) {
		putExit(w, 0, b->pc + 4 * (uint32_t) b->count, skip, far, count);
		return;
	}
	uint32_t pc = b->pc + 4 * (uint32_t) (b->count - 2), instr = b->words[b->count - 2];
	uint32_t after = pc + 8, target = pc + 4 + ((uint32_t) (int32_t) (int16_t) instr << 2);
	int op = instr >> 26;
	if (op == 0) {
		put(w, OP_JR, skip, 0, 0, 0)->count = count;
		return;
	}
	if (op == 0x02 || op == 0x03) {
		if (b->idle) {
			put(w, OP_IDLE, 0, 0, 0, index)->count = count;
			count = 0;
		}
		putExit(w, 0, branchTo(b->words, pc, instr), skip, far, count);
		return;
	}
	if (target == after) {
		putExit(w, 0, target, skip, far, count);
		return;
	}
	bool rounds = target <= pc && !b->balanced, first = b->idle || rounds;
	struct Op* o = put(w, far ? OP_BNEXT_FAR : (w->late ? condition(instr) : OP_BNEXT) + first, instr >> 21 & 31, instr >> 16 & 31, 0, target);
	o->count = count;
	if (b->idle) put(w, OP_IDLE, 0, 0, 0, index);
	if (rounds) put(w, OP_ROUND, 0, 0, 0, index);
	putExit(w, 0, target, skip, far, 0);
	o->c = (uint8_t) (w->p - o);
	putExit(w, 1, after, skip, far, 0);
}

// The block's instruction i, with pending the load in flight as it begins (NO_LOAD: none; DYNAMIC: some).
// Returns the one it leaves (DYNAMIC: some or none).
static int putInstruction(struct Row* w, int i, int pending) {
	struct Block* b = w->b;
	uint32_t instr = b->words[i];
	int op = instr >> 26;
	bool delay = b->delay && i == b->count - 1;
	w->cycles += b->uncached ? 5 : 1;
	if (!w->inl[i]) {
		putHelper(w, i, delay);
		return DYNAMIC;
	}
	bool immediate = immediateLoad(b, i);
	int wrote = written(instr);
	if (op >= 0x20) {
		putMemory(w, i, immediate);
	} else if (op == 0x12) {
		putGte(w, i);
	} else if (kind(instr) == 2) {
		w->late = lateBranch(b, w->inl, i, pending);
		putBranch(w, i);
		wrote = op == 0x03 || (op == 0x01 && (instr >> 16 & 0x1E) == 0x10) ? 31 : op == 0 && (instr & 63) == 0x09 ? (int) (instr >> 11 & 31) : 0;
	} else {
		putAlu(w, i);
	}
	int leaves = immediate ? NO_LOAD : leavesLoad(instr);
	if (leaves != NO_LOAD) return leaves;  // (it landed the one before itself)
	if (pending != NO_LOAD) put(w, OP_COMMIT, wrote, 0, 0, 0);
	return NO_LOAD;
}

// A block's operations from start; NULL when they don't fit before end.
uint8_t* opsCompile(struct Jit* j, struct Block* b, uint8_t* start, uint8_t* end) {
	enum { MOST = 8 * BLOCK_MAX + (BLOCK_MAX + 2) * SLOW_OPS + 32 };
	struct Row w;
	w.start = w.p = (struct Op*) (void*) start;
	w.end = (struct Op*) (void*) end;
	w.j = j;
	w.b = b;
	w.cycles = 0;
	w.late = false;
	w.slows = 0;
	if (w.end - w.start < MOST) return NULL;
	for (int i = 0; i < b->count; i++) w.inl[i] = inlinable(b, i);
	struct Op *enter = put(&w, w.inl[0] ? OP_ENTER : OP_NONE, 0, 0, 0, 0), *second = NULL;
	int pending = w.inl[0] ? NO_LOAD : DYNAMIC;
	for (int i = 0; i < b->count; i++) {
		b->at[GENERIC][i] = (uint16_t) ((uint8_t*) w.p - start);
		pending = putInstruction(&w, i, pending);
		if (!i) second = w.p;
	}
	putEnd(&w, pending == NO_LOAD, false);
	if (w.inl[0]) {
		// The first instruction with a load in flight, then on with the second's; or all of a block that begins
		// with its branch, whose way it decides at another place
		enter->imm = (uint32_t) (w.p - enter);
		w.cycles = 0;
		pending = putInstruction(&w, 0, DYNAMIC);
		if (b->delay && b->count == 2) {
			pending = putInstruction(&w, 1, pending);
			putEnd(&w, pending == NO_LOAD, true);
		} else {
			// (the second goes on with as many cycles not counted as here)
			struct Op* jump = put(&w, OP_JUMP, 0, 0, 0, 0);
			jump->imm = (uint32_t) (int32_t) (second - jump);
		}
	}
	for (int s = 0; s < w.slows; s++) {
		struct SlowOp* o = (struct SlowOp*) (void*) w.p;
		*o = w.slow[s].op;
		o->back = (int32_t) (w.slow[s].back - w.p);
		w.slow[s].from->imm |= (uint32_t) (w.p - w.slow[s].from) << 16;
		w.p += SLOW_OPS;
	}
	return (uint8_t*) w.p;
}

// The way in is the runner itself; the way out and the dispatcher are operations.
void opsStubs(struct Jit* j) {
	run(NULL, 0, NULL);
	struct Op* o = (struct Op*) (void*) j->arena;
	o[0] = (struct Op) { labels[OP_LEAVE], 0, 0, 0, 0, 0 };
	o[1] = (struct Op) { labels[OP_DISPATCH], 0, 0, 0, 0, 0 };
	j->enter = run;
	j->leave = (uint8_t*) &o[0];
	j->dispatch = (uint8_t*) &o[1];
	j->used = (2 * sizeof *o + 15) & ~(size_t) 15;
	j->chunkEnd = 0;
}

// The exit at site goes straight on to a block, or (NULL) through its link.
void opsPatchJump(uint8_t* site, uint8_t* to) {
	((struct Op*) (void*) site)[1].run = to;
}

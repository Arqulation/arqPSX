/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef JIT_COMPILE_H
#define JIT_COMPILE_H

// The parts of compiling a block that don't depend on the host CPU. Each backend includes this
// at its end, after its struct Compile and the pieces of code below put together.

// The Fast mode: whether the block's instruction i, a load, can write its register at once, the
// next instruction (in the block) not naming it in either register field.
static bool immediateLoad(struct Block* b, int i) {
	uint32_t instr = b->words[i];
	int op = instr >> 26, rt = instr >> 16 & 31;
	if (!b->fast || op < 0x20 || op > 0x25 || op == 0x22 || i + 1 >= b->count) return false;
	uint32_t next = b->words[i + 1];
	return rt != (int) (next >> 21 & 31) && rt != (int) (next >> 16 & 31);
}

// The Fast mode: whether the block's conditional branch at i can be decided at the block's end, its
// compiled delay slot writing neither register it compares and no load in flight changing one.
bool lateBranch(struct Block* b, const bool* inl, int i, int pending) {
	uint32_t instr = b->words[i];
	int op = instr >> 26, rs = instr >> 21 & 31, rt = instr >> 16 & 31;
	if (!b->fast || !b->delay || i != b->count - 2 || !inl[i + 1]) return false;
	if (op == 0x02 || op == 0x03) return true;
	if (op != 0x01 && (op < 0x04 || op > 0x07)) return false;
	if (op == 0x01 && (rt & 0x1E) == 0x10) return false;
	bool two = op == 0x04 || op == 0x05;
	if (pending == DYNAMIC || pending == rs || (two && pending == rt)) return false;
	int w = written(b->words[i + 1]);
	return !w || (w != rs && !(two && w == rt));
}

// The Fast mode: whether the block's conditional branch at i, not late, can keep which way it goes
// (taken or not) in a host register over its compiled delay slot, which calls no C on its way.
bool flagBranch(struct Block* b, const bool* inl, int i) {
	uint32_t instr = b->words[i], slot = b->words[i + 1];
	int op = instr >> 26, rt = instr >> 16 & 31, sop = slot >> 26, fn = slot & 63;
	if (!b->fast || !b->delay || i != b->count - 2 || !inl[i + 1]) return false;
	if (op != 0x01 && (op < 0x04 || op > 0x07)) return false;
	if (op == 0x01 && (rt & 0x1E) == 0x10) return false;
	return sop != 0x12 && sop != 0x32 && sop != 0x3A && !(sop == 0 && fn >= 0x10 && fn <= 0x1B);
}

static bool aluInlinable(uint32_t instr) {
	int op = instr >> 26, fn = instr & 63;
	if (op == 0) {
		return fn == 0x00 || fn == 0x02 || fn == 0x03 || fn == 0x04 || fn == 0x06 || fn == 0x07 ||
		       (fn >= 0x10 && fn <= 0x13) || (fn >= 0x18 && fn <= 0x1B) || (fn >= 0x20 && fn <= 0x27) ||
		       fn == 0x2A || fn == 0x2B;
	}
	return op >= 0x08 && op <= 0x0F;
}

static bool gteInlinable(uint32_t instr) {
	int rs = instr >> 21 & 31;
	return (instr & 0x02000000) || rs == 0 || rs == 2 || rs == 4 || rs == 6;
}

// Whether the block's instruction i is compiled (otherwise it goes through the interpreter).
static bool inlinable(struct Block* b, int i) {
	uint32_t instr = b->words[i];
	int op = instr >> 26;
	// With PGXP, loads, stores and the GTE's moves go through the interpreter, which follows them
	if (PGXP_GetModes() && ((op >= 0x20 && op <= 0x2E) || op == 0x32 || op == 0x3A || (op == 0x12 && !(instr & 0x02000000)) ||
	                        cpuPgxpTracked(instr))) {
		return false;
	}
	if ((op == 0x22 || op == 0x26) && b->fast) return i > 0;
	if ((op == 0x2A || op == 0x2E) && b->fast) return true;
	if (op >= 0x20 && op <= 0x25 && op != 0x22) return true;
	if (op == 0x28 || op == 0x29 || op == 0x2B) return true;
	if (op == 0x12) return gteInlinable(instr);
	if (op == 0x32 || op == 0x3A) return true;
	if (kind(instr) == 2) return b->delay && i == b->count - 2;
	return aluInlinable(instr);
}

// Whether a compiled instruction may leave its fast path for the interpreter.
static bool fallible(uint32_t instr) {
	int op = instr >> 26, fn = instr & 63;
	return (op >= 0x20 && op <= 0x2B) || op == 0x2E || op == 0x12 || op == 0x32 || op == 0x3A || op == 0x08 ||
	       (op == 0 && (fn == 0x20 || fn == 0x22 || (fn >= 0x10 && fn <= 0x1B)));
}

// The most cycles from instruction s's start to the start of the next instruction through the
// interpreter (whose own check comes after it), or of the last one: each fetch (5 from the ROM
// through KSEG1, where the bus takes 4), each load's (2 more when no load came just before, the
// bus's 3 and 2 more), and each GTE wait, at most the command before it in the block takes. The first GTE wait is the GTE's own (*gte): the check then starts
// from when the GTE is done. *reads counts the reads, each of which a GPU block transfer may make
// dmaSteal longer.
static int boundFrom(struct Jit* j, struct Block* b, const bool* inl, int s, bool* gte, int* reads) {
	int sum = 0, last = -1;
	int step = j->clock < 100 ? (99 + j->clock) / j->clock : 1;  // an instruction's own cycles at most
	*gte = false;
	*reads = 0;
	for (int t = s; t < b->count - 1 && inl[t]; t++) {
		uint32_t instr = b->words[t];
		int op = instr >> 26, fn = instr & 63;
		if ((op >= 0x20 && op <= 0x26) || op == 0x32) ++*reads;
		if (op == 0 && (fn == 0x10 || fn == 0x12)) sum += 37;  // the longest multiply or divide
		sum += (b->uncached ? 4 : 0) + step + (op >= 0x20 && op <= 0x25 ? 7 : op == 0x32 ? 6 : 0);
		if (op == 0x12 || op == 0x32 || op == 0x3A) {
			if (last >= 0) sum += last;
			else *gte = true;
			if (instr & 0x02000000) last = j->gteCost[instr & 0x3F];
		}
	}
	return sum;
}

static void stUnknown(struct State* s) {
	memset(s->absorb, -1, sizeof s->absorb);
	s->aw = -1;
	s->awOr = 0;
	s->awDirty = false;
	s->fudge = -1;
	s->fudgeDirty = false;
	s->cycles = 0;
	s->steps = 0;
}

static bool allZero(const struct State* s) {
	for (int i = 0; i < 32; i++) {
		if (s->absorb[i]) return false;
	}
	return true;
}

// An instruction's cycle. At another CPU clock the Exact mode counts them apart, for cpu.clockPart to
// carry what's left of one to the next as the interpreter does, wherever the blocks begin and end.
static void stStep(struct Compile* k) {
	if (k->fast || k->j->clock == 100) k->st.cycles++;
	else k->st.steps++;
}

// The fetch's cycle, unless the register absorbWhich names still hides some of a load's wait.
static void stAbsorbStep(struct Compile* k) {
	struct State* s = &k->st;
	if (k->fast) {
		stStep(k);
		return;
	}
	if (s->aw >= 0) {
		int v = s->absorb[s->aw];
		if (v == 0) {
			stStep(k);
		} else if (v > 0) {
			s->absorb[s->aw] = v - 1;
			bStoreAbsorb(k, s->aw, v - 1);
		} else {
			bAbsorbStepAt(k, s->aw);
		}
	} else if (allZero(s)) {
		stStep(k);
	} else {
		bAbsorbStepIndirect(k, s->awOr);
	}
}

void stUses(struct Compile* k, int reg) {
	struct State* s = &k->st;
	if (k->fast) return;
	if (reg && s->absorb[reg]) {
		bStoreAbsorb(k, reg, 0);
		s->absorb[reg] = 0;
	}
}

// commitLoad for the load the instruction before left in flight: reg is its register, NO_LOAD for
// none, DYNAMIC when it isn't known (the generic block's first instruction).
void stCommit(struct Compile* k, int reg) {
	struct State* s = &k->st;
	if (k->fast) {
		if (reg == DYNAMIC) bCommitEntryFast(k);
		else if (reg != NO_LOAD) bCommitLoadFast(k, reg);
		return;
	}
	if (reg == DYNAMIC) {
		stFlush(k);
		bCommitDynamic(k);
		int cycles = s->cycles;
		stUnknown(s);
		s->cycles = cycles;
		return;
	}
	if (reg != NO_LOAD) {
		bCommitLoad(k, reg);
		s->absorb[reg] = -1;
	}
	if (s->fudge != reg) {
		s->fudge = reg;
		s->fudgeDirty = true;
	}
	int bits = reg & 0x1F;
	if (s->aw >= 0) {
		if ((s->aw | bits) != s->aw) {
			s->aw |= bits;
			s->awDirty = true;
		}
	} else {
		s->awOr |= bits;
	}
}

// A read's start: the register absorbWhich names hides nothing more, and absorbWhich is 0. Returns
// the read's extra 2 cycles when no load came just before (0 or 2), or -1 when that's memory's.
int stBeginRead(struct Compile* k) {
	struct State* s = &k->st;
	if (k->fast) return 0;
	if (s->aw >= 0) {
		if (s->absorb[s->aw]) {
			bStoreAbsorb(k, s->aw, 0);
			s->absorb[s->aw] = 0;
		}
	} else if (!allZero(s)) {
		bZeroAbsorbIndirect(k, s->awOr);
	}
	s->aw = 0;
	s->awOr = 0;
	s->awDirty = true;
	return s->fudge >= 0 ? (s->fudge >> 4) & 2 : -1;
}

// An uncached fetch: the register absorbWhich names hides nothing more, absorbWhich is 0, and the
// bus takes 4 cycles.
static void stUncachedFetch(struct Compile* k) {
	struct State* s = &k->st;
	if (k->fast) {
		s->cycles += 4;
		return;
	}
	if (s->aw >= 0) {
		if (s->absorb[s->aw]) {
			bStoreAbsorb(k, s->aw, 0);
			s->absorb[s->aw] = 0;
		}
	} else if (!allZero(s)) {
		bZeroAbsorbIndirect(k, s->awOr);
	}
	if (s->aw) {
		s->aw = 0;
		s->awOr = 0;
		s->awDirty = true;
	}
	s->cycles += 4;
}

// After MFHI/MFLO's wait, which takes from the absorb absorbWhich names while it waits.
void stAfterWait(struct Compile* k) {
	struct State* s = &k->st;
	for (int i = 0; i < 32; i++) {
		if (s->absorb[i] > 0) s->absorb[i] = -1;
	}
}

// The CPU clock option in the Fast and Balanced modes: the core's cycles at its clock, at least one
static int stClocked(struct Compile* k, int cycles) {
	if (cycles && k->fast && k->j->clock != 100) {
		cycles = (cycles * 100 + k->j->clock / 2) / k->j->clock;
		if (cycles < 1) cycles = 1;
	}
	return cycles;
}

static void stFlushCycles(struct Compile* k) {
	if (k->st.cycles) {
		bAddCycles(k, stClocked(k, k->st.cycles));
		k->st.cycles = 0;
	}
	if (k->st.steps) {
		bAddSteps(k, k->st.steps);
		k->st.steps = 0;
	}
}

// The Fast mode: the instructions whose fast path reads the cycle count (the GTE's and the
// multiplier's waits); the others' cycles wait until a call into C or the block's end.
static bool readsCycles(uint32_t instr) {
	int op = instr >> 26, fn = instr & 63;
	return op == 0x12 || op == 0x32 || op == 0x3A || (op == 0 && fn >= 0x10 && fn <= 0x1B);
}

// Memory gets everything the compiler kept to itself.
void stFlush(struct Compile* k) {
	struct State* s = &k->st;
	stFlushCycles(k);
	if (k->fast) return;
	if (s->aw >= 0 && s->awDirty) {
		bStoreAw(k, s->aw);
		s->awDirty = false;
	} else if (s->aw < 0 && s->awOr) {
		bOrAw(k, s->awOr);
		s->awOr = 0;
	}
	if (s->fudgeDirty) {
		bStoreFudge(k, s->fudge);
		s->fudgeDirty = false;
	}
}

// The Fast and Balanced modes: the registers known after instr (LUI, then ADDIU and ORI of known
// ones); any other write makes its register unknown.
void stKnown(struct Compile* k, uint32_t instr) {
	int op = instr >> 26, rs = instr >> 21 & 31, fn = instr & 63;
	int w = op == 0x03 ? 31 : op == 0 && fn == 0x09 ? (int) (instr >> 11 & 31) : written(instr);
	if (!w) return;
	bool known = op == 0x0F || ((op == 0x09 || op == 0x0D) && (k->known >> rs & 1));
	k->known &= ~(1u << w);
	if (!known) return;
	k->value[w] = op == 0x0F ? (instr & 0xFFFF) << 16 : op == 0x09 ? k->value[rs] + (uint32_t) (int32_t) (int16_t) instr : k->value[rs] | (instr & 0xFFFF);
	k->known |= 1u << w;
}

// The guest register an instruction writes, as a mask (blockHint's registers no longer as they were).
uint32_t writes(uint32_t instr) {
	int op = instr >> 26;
	if (op == 0x00) return 1u << (instr >> 11 & 31);
	if (op == 0x03) return 1u << 31;
	if (op == 0x01 && (instr >> 20 & 1)) return 1u << 31;
	if ((op >= 0x08 && op <= 0x0F) || (op >= 0x20 && op <= 0x26)) return 1u << (instr >> 16 & 31);
	if ((op == 0x10 || op == 0x12) && !(instr & 0x02000000) && ((instr >> 21 & 31) == 0 || (instr >> 21 & 31) == 2)) return 1u << (instr >> 16 & 31);
	return 0;
}

// One version of a block's code, from start; NULL when it doesn't fit before end. The careful one
// is compiled first: the others hand over to it near the limit.
uint8_t* backendCompile(struct Jit* j, struct Block* b, int version, uint8_t* start, uint8_t* end, uint8_t* cold, uint8_t* coldEnd, uint8_t** hotEnd) {
	struct Compile k;
	k.late = false;
	j->pendingCount = 0;
	bBegin(&k, j, start, end);
	k.coldP = cold;
	k.coldEnd = coldEnd;
	k.fast = b->fast;
	k.balanced = b->balanced;
	k.codePages = b->fast || b->uncached;
	bool inl[BLOCK_MAX];
	for (int i = 0; i < b->count; i++) {
		inl[i] = inlinable(b, i);
	}
	bCacheBegin(&k, b);
	k.hint = j->hint;
	k.written = 0;
	k.cop2 = false;
	k.cop2Once = version != CAREFUL;
	k.known = 1;
	k.value[0] = 0;
	stUnknown(&k.st);
	if (version == CLEAN) {
		memset(k.st.absorb, 0, sizeof k.st.absorb);
	}
	if (version != CAREFUL && !b->fast) {
		bool gte;
		int reads;
		int bound = boundFrom(j, b, inl, 0, &gte, &reads);
		bDecline(&k, bound, gte, reads, b->body[CAREFUL]);
	}
	int pending = version == CLEAN ? NO_LOAD : DYNAMIC;
	struct Slow slow[BLOCK_MAX];
	int slowCount = 0;
	for (int i = 0; i < b->count; i++) {
		uint32_t a = b->pc + 4 * i, instr = b->words[i];
		bool delay = b->delay && i == b->count - 1;
		if (version == CAREFUL && i && !b->fast) {
			// Memory has everything before each instruction, and the code assumes nothing: a line
			// that missed goes on here, after its fill
			stFlush(&k);
			stUnknown(&k.st);
			bCheck(&k, 0, false, 0, i);
		}
		if (i && !(a & 0xF) && !b->uncached && !b->fast) {
			// A new cache line: on while it's as last checked
			stFlushCycles(&k);
			bLineCheck(&k, b, (a >> 4) - (b->pc >> 4), i);
		}
		b->at[version][i] = (uint16_t) (bHere(&k) - start);
		if (b->uncached) stUncachedFetch(&k);
		stAbsorbStep(&k);
		// (The Fast mode's blocks run to their end; the limit is the dispatcher's.)
		bool after = version != CAREFUL && i + 1 < b->count && !delay && !b->fast;
		if (!inl[i]) {
			stFlush(&k);
			bHelper(&k, (const void*) cpuJitExecute, a, instr, delay);
			stUnknown(&k.st);
			k.cop2 = false;
			k.written = ~0u;
			if (after) {
				bool gte;
				int reads;
				int bound = boundFrom(j, b, inl, i + 1, &gte, &reads);
				bCheck(&k, bound, gte, reads, i + 1);
			}
		} else {
			if (fallible(instr) && (!b->fast || readsCycles(instr))) stFlushCycles(&k);
			struct State before = k.st;
			k.slowCount = 0;
			k.faultCount = 0;
			k.cold.site = NULL;
			int op = instr >> 26;
			k.immediate = immediateLoad(b, i);
			if (op == 0x22 || op == 0x26 || op == 0x2A || op == 0x2E) emitUnaligned(&k, instr, pending);
			else
			if (op >= 0x20 && op <= 0x25) emitLoad(&k, instr, pending);
			else if (op == 0x32 || op == 0x3A) emitGteMemory(&k, instr, pending);
			else if (op >= 0x28) emitStore(&k, instr, pending);
			else if (op == 0x12) emitGte(&k, instr, pending);
			else if (kind(instr) == 2) {
				k.late = lateBranch(b, inl, i, pending);
				k.flag = !k.late && flagBranch(b, inl, i);
				emitBranch(&k, a, instr, pending);
			}
			else emitAlu(&k, instr, pending);
			if (k.slowCount || k.cold.site || k.faultCount) {
				// The scratchpad and slow paths, after the block's end
				struct Slow* d = &slow[slowCount++];
				d->cold = k.cold;
				memcpy(d->sites, k.slows, k.slowCount * sizeof *k.slows);
				d->count = k.slowCount;
				memcpy(d->faults, k.faults, k.faultCount * sizeof *k.faults);
				d->faultCount = k.faultCount;
				d->before = before;
				d->i = i;
				d->after = after;
				d->back = bHere(&k);
				d->cyclesAfter = k.st.cycles;
				d->commit = k.immediate;
			}
		}
		k.written |= writes(instr);
		pending = k.immediate ? NO_LOAD : leavesLoad(instr);
		k.immediate = false;
		if (b->fast) stKnown(&k, instr);
		else k.known = 1;
	}
	stFlush(&k);
	struct State atEnd = k.st;
	// The next block's version, when the state here decides it
	int next = b->fast || pending != NO_LOAD ? GENERIC : allZero(&k.st) ? CLEAN : DYNAMIC;
	for (int r = 0; r < 32 && next == DYNAMIC; r++) {
		if (k.st.absorb[r] > 0) next = GENERIC;
	}
	bEnd(&k, b, next);
	for (int s = 0; s < slowCount; s++) {
		// Memory as it stood before the instruction, then the interpreter, which leaves memory as
		// the fast path's state has it; then back after the fast path
		struct Slow* d = &slow[s];
		int i = d->i;
		memcpy(k.slows, d->sites, d->count * sizeof *k.slows);
		k.slowCount = d->count;
		if (d->cold.site) bCold(&k, &d->cold);
		bPatchSlows(&k);
		for (int f = 0; f < d->faultCount; f++) {
			j->pending[j->pendingCount].site = d->faults[f];
			j->pending[j->pendingCount++].stub = bHere(&k);
		}
		k.st = d->before;
		stFlush(&k);
		bSlowBegin(&k, b, i);
		// (a load's slow way is mostly a device's register: cpuJitLoad skips the decoding)
		int op = b->words[i] >> 26;
		bool load = op >= 0x20 && op <= 0x25 && op != 0x22;
		bHelper(&k, load ? (const void*) cpuJitLoad : (const void*) cpuJitExecute, b->pc + 4 * i, b->words[i], b->delay && i == b->count - 1);
		if (d->commit) bCommitDynamicFast(&k);
		// (the fast path's cycles still to come after the instruction aren't this way's)
		int later = stClocked(&k, d->cyclesAfter);
		if (b->fast && later) bAddCycles(&k, -later);
		if (d->after) {
			bool gte;
			int reads;
			int bound = boundFrom(j, b, inl, i + 1, &gte, &reads);
			bCheck(&k, bound, gte, reads, i + 1);
		}
		bJumpTo(&k, d->back);
	}
	k.st = atEnd;
	uint8_t* done = bFinish(&k, b);
	*hotEnd = k.hotEnd ? k.hotEnd : done;
	return done;
}

#endif

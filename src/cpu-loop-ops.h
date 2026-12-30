/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
// The instructions of cpu-loop.h's loop, included by it once for each way (WAY; L names its labels). Each is
// executeInstr's: its operands, its cycle, the load in flight, its result.

// The instruction goes to executeInstr instead, or with its fetch to cpuStep
#define SLOW do { if (WAY == LOADED_WAY) goto slow; goto slowNone; } while (0)
#define STEP do { if (WAY == LOADED_WAY) goto step; goto stepNone; } while (0)

// Its cycle, or one that a load hides, then the loads whose hiding it ends
#define CYCLE do { \
		if (WAY != CLEAN_WAY && (hidden >> which & 1)) { \
			if (!--c->absorb[which]) hidden &= ~(1u << which); \
		} else { \
			cycles++; \
		} \
		hidden &= op->keeps; \
	} while (0)

// commitLoad, for the load in flight (of register reg) or none
#define COMMIT_TO(reg) do { \
		if (WAY == LOADED_WAY) { \
			uint32_t const loaded = (reg); \
			R[loaded] = loadValue; \
			R[0] = 0; \
			c->absorb[loaded] = c->ldAbsorb; \
			hidden = (hidden & ~(1u << loaded)) | (uint32_t) (c->ldAbsorb != 0) << loaded; \
			c->readFudge = (uint8_t) loaded; \
			which |= loaded; \
		} else if (WAY == HIDING_WAY) { \
			R[NO_LOAD] = loadValue; \
			c->absorb[NO_LOAD] = c->ldAbsorb; \
			c->readFudge = NO_LOAD; \
			which |= NO_LOAD & 0x1F; \
		} \
	} while (0)
#define COMMIT COMMIT_TO(loadReg)
// (and when the instruction loads the same register)
#define COMMIT_UNLESS_SAME COMMIT_TO(loadReg == op->rt ? 0 : loadReg)

// On to the instruction after, in the way it's to run
#define GO(as) goto *(&&cleanSlow + op->way[as])
#define ON do { \
		if (__builtin_expect(cycles >= limit, 0)) goto leaveNone; \
		if (WAY == CLEAN_WAY) GO(CLEAN_WAY); \
		if (WAY == LOADED_WAY) GO(HIDING_WAY); \
		GO(hidden >> which & 1 ? HIDING_WAY : CLEAN_WAY); \
	} while (0)
#define NEXT do { op = next; next = op + 1; ON; } while (0)
#define NEXT_LOADED do { \
		op = next; \
		next = op + 1; \
		if (__builtin_expect(cycles >= limit, 0)) goto leave; \
		GO(LOADED_WAY); \
	} while (0)
// The delay slot, then the instruction at address
#define JUMP(address) do { JUMP_TO(address); ON; } while (0)
#define JUMP_TO(address) \
		struct Decoded* target; \
		FIND(target, address); \
		op = slot = next; \
		if (__builtin_expect(target == op, 0)) { \
			away[0].pc = op->pc; \
			away[1].pc = op->pc + 4; \
			target = away; \
		} \
		next = target
// (and when it's a little way back)
#define JUMP_BACK(address) do { \
		uint32_t const back = (address); \
		JUMP_TO(back); \
		if (__builtin_expect(cycles >= limit, 0)) goto leaveNone; \
		if (p->laps.to != back) { \
			p->laps.to = back; \
			p->laps.count = -1; \
			p->laps.timing = false; \
		} else if (__builtin_expect(++p->laps.count >= 0, 0)) { \
			loadReg = NO_LOAD; \
			goto lap; \
		} \
		ON; \
	} while (0)
#define BRANCH(taken) BRANCH_BY(taken, JUMP)
#define BRANCH_BACK(taken) BRANCH_BY(taken, JUMP_BACK)
#define BRANCH_BY(taken, jump) do { \
		bool const jumps = (taken); \
		CYCLE; \
		COMMIT; \
		if (jumps) jump(op->value); \
		op = slot = next; \
		next = op + 1; \
		ON; \
	} while (0)

#define RESULT(reg, v) do { \
		uint32_t const result = (v); \
		CYCLE; \
		COMMIT; \
		R[op->reg] = result; \
		NEXT; \
	} while (0)

#define S R[op->rs]
#define T R[op->rt]

L(Slow):
	SLOW;
L(Line): {
	// The end of a line: the next one's first instruction, when it's there
	uint32_t const pc = op->pc;
	struct DecodedLine* const line = lines[pc >> 4 & 255];
	if (__builtin_expect(line->at == pc + 1, 1)) {
		struct Decoded* first = line->op;
		if (slot == op) {
			// (a jump in it, or a jump to it, as JUMP looks for within a line)
			if (isJump(first->kind) || next == first) STEP;
			slot = first;
		}
		if (next == op + 1) next = first + 1;
		op = first;
		GO(WAY);
	}
}
// (not there: on into the miss)
L(Miss): {
	// The line filled, then the instruction where it is in it, and the one after, whose line may have gone
	uint32_t const pc = op->pc, after = next->pc;
	int cost;
	if (rom && !uncachedRom(p, pc)) {
		if (WAY == LOADED_WAY) goto leave;
		goto leaveNone;
	}
	struct DecodedLine* const line = fillLine(p, pc, &cost, ways);
	if (!line) STEP;
	if (cost) {
		cycles += cost;
		hidden &= ~(1u << which);
		which = 0;
	}
	struct Decoded* const found = &line->op[pc >> 2 & 3];
	bool const delay = slot == op;
	struct Decoded* then = found + 1;
	if (next != op + 1) FIND(then, after);
	slot = delay ? found : NULL;
	op = found;
	next = then;
	if (delay && (isJump(op->kind) || next == op)) STEP;
	if (WAY == LOADED_WAY) GO(LOADED_WAY);
	GO(HIDING_WAY);
}
L(Uncached):
	// The word from memory each time, which ends a load's hiding too
	cycles += 4;
	hidden &= ~(1u << which);
	which = 0;
	goto *(&&cleanSlow + ways[op->kind][WAY == LOADED_WAY ? LOADED_WAY : HIDING_WAY]);
L(Nop):
	CYCLE;
	COMMIT;
	NEXT;
L(Sll): RESULT(rd, T << op->value);
L(Srl): RESULT(rd, T >> op->value);
L(Sra): RESULT(rd, (uint32_t) ((int32_t) T >> op->value));
L(Sllv): RESULT(rd, T << (S & 31));
L(Srlv): RESULT(rd, T >> (S & 31));
L(Srav): RESULT(rd, (uint32_t) ((int32_t) T >> (S & 31)));
L(Addu): RESULT(rd, S + T);
L(Subu): RESULT(rd, S - T);
L(And): RESULT(rd, S & T);
L(Or): RESULT(rd, S | T);
L(Xor): RESULT(rd, S ^ T);
L(Nor): RESULT(rd, ~(S | T));
L(Slt): RESULT(rd, (int32_t) S < (int32_t) T);
L(Sltu): RESULT(rd, S < T);
L(Add): {
	uint32_t const s = S, t = T, sum = s + t;
	if (__builtin_expect((~(s ^ t) & (s ^ sum)) >> 31, 0)) SLOW;
	RESULT(rd, sum);
}
L(Sub): {
	uint32_t const s = S, t = T, sum = s - t;
	if (__builtin_expect(((s ^ t) & (s ^ sum)) >> 31, 0)) SLOW;
	RESULT(rd, sum);
}
L(Addiu): RESULT(rt, S + op->value);
L(Addi): {
	uint32_t const s = S, sum = s + op->value;
	if (__builtin_expect((~(s ^ op->value) & (s ^ sum)) >> 31, 0)) SLOW;
	RESULT(rt, sum);
}
L(Slti): RESULT(rt, (int32_t) S < (int32_t) op->value);
L(Sltiu): RESULT(rt, S < op->value);
L(Andi): RESULT(rt, S & op->value);
L(Ori): RESULT(rt, S | op->value);
L(Xori): RESULT(rt, S ^ op->value);
L(Lui): RESULT(rt, op->value);

// waitMuldiv, then the result (r0 stays 0)
#define FROM_MULDIV(reg) do { \
		CYCLE; \
		COMMIT; \
		int64_t const wait = c->muldivDone - cycles; \
		if (wait == 1) { \
			c->muldivDone--; \
		} else if (wait > 0) { \
			if (WAY != CLEAN_WAY && (hidden >> which & 1)) { \
				int const left = c->absorb[which] - (int) (wait < 255 ? wait : 255); \
				c->absorb[which] = (uint8_t) (left > 0 ? left : 0); \
				if (left <= 0) hidden &= ~(1u << which); \
			} \
			cycles = c->muldivDone; \
		} \
		R[op->rd] = R[reg]; \
		R[0] = 0; \
		NEXT; \
	} while (0)
L(Mfhi): FROM_MULDIV(32);
L(Mflo): FROM_MULDIV(33);
#undef FROM_MULDIV
L(Mthi): {
	uint32_t const s = S;
	CYCLE;
	COMMIT;
	R[32] = s;
	NEXT;
}
L(Mtlo): {
	uint32_t const s = S;
	CYCLE;
	COMMIT;
	R[33] = s;
	NEXT;
}
L(Mult): {
	uint32_t const s = S;
	int64_t const product = (int64_t) (int32_t) s * (int32_t) T;
	CYCLE;
	c->muldivDone = cycles + multCycles[__builtin_clz((s ^ (uint32_t) ((int32_t) s >> 31)) | 0x400)];
	COMMIT;
	R[32] = (uint32_t) ((uint64_t) product >> 32);
	R[33] = (uint32_t) product;
	NEXT;
}
L(Multu): {
	uint32_t const s = S;
	uint64_t const product = (uint64_t) s * T;
	CYCLE;
	c->muldivDone = cycles + multCycles[__builtin_clz(s | 0x400)];
	COMMIT;
	R[32] = (uint32_t) (product >> 32);
	R[33] = (uint32_t) product;
	NEXT;
}
L(Div):
	cpuJitDivide(p, S, T, 1);
	CYCLE;
	c->muldivDone = cycles + 37;
	COMMIT;
	NEXT;
L(Divu):
	cpuJitDivide(p, S, T, 0);
	CYCLE;
	c->muldivDone = cycles + 37;
	COMMIT;
	NEXT;

L(J):
	CYCLE;
	COMMIT;
	JUMP(op->value);
L(Jal):
	CYCLE;
	COMMIT;
	R[31] = op->pc + 8;
	JUMP(op->value);
L(Jr): {
	uint32_t const s = S;
	CYCLE;
	COMMIT;
	JUMP(s);
}
L(Jalr): {
	uint32_t const s = S;
	CYCLE;
	COMMIT;
	R[op->rd] = op->pc + 8;
	R[0] = 0;
	JUMP(s);
}
L(Beq): BRANCH(S == T);
L(Bne): BRANCH(S != T);
L(Blez): BRANCH((int32_t) S <= 0);
L(Bgtz): BRANCH((int32_t) S > 0);
L(Bltz): BRANCH((int32_t) S < 0);
L(Bgez): BRANCH((int32_t) S >= 0);
L(JBack):
	CYCLE;
	COMMIT;
	JUMP_BACK(op->value);
L(BeqBack): BRANCH_BACK(S == T);
L(BneBack): BRANCH_BACK(S != T);
L(BlezBack): BRANCH_BACK((int32_t) S <= 0);
L(BgtzBack): BRANCH_BACK((int32_t) S > 0);
L(BltzBack): BRANCH_BACK((int32_t) S < 0);
L(BgezBack): BRANCH_BACK((int32_t) S >= 0);

// The address: RAM or the scratchpad (inScratch), aligned; anywhere else is cpuStep's
#define ADDRESS(mask) ADDRESS_OR(mask, SLOW)
#define ADDRESS_OR(mask, elsewhere) \
	uint32_t const a = S + op->value; \
	uint8_t* at = plainMemory(p, a); \
	bool inScratch = false; \
	if (__builtin_expect(a & (mask), 0)) SLOW; \
	if (__builtin_expect(!at, 0)) { \
		if (!scratchpad(a)) elsewhere; \
		at = p->scratch + (a & 0x3FF); \
		inScratch = true; \
	}
// beginRead and RAM's time (less for LWC2)
#define READ_TIME(less) do { \
		hidden &= ~(1u << which); \
		which = 0; \
		if (inScratch) { \
			c->ldAbsorb = 0; \
		} else { \
			uint32_t const time = p->dmaSteal + 5 - (less); \
			cycles += time + (WAY == LOADED_WAY ? 0 : 2); \
			c->ldAbsorb = (uint8_t) time; \
		} \
	} while (0)
// (a device's register through the bus, which may look at the time and at where the program is)
#define LOAD_DEVICE(type, read) do { \
		if (!deviceRegister(a)) SLOW; \
		CYCLE; \
		COMMIT_UNLESS_SAME; \
		c->pc = next->pc; \
		c->next = next->pc + 4; \
		c->absorbWhich = (uint8_t) which; \
		hidden &= ~(1u << which); \
		which = 0; \
		p->cycles = cycles; \
		loadValue = (uint32_t) (int32_t) (type) read(p, a); \
		cycles = p->cycles; \
		loadReg = op->rt; \
		op = next; \
		next = op + 1; \
		goto afterDevice; \
	} while (0)
#define LOAD(type, mask, read) do { \
		ADDRESS_OR(mask, LOAD_DEVICE(type, read)); \
		type v; \
		memcpy(&v, at, sizeof v); \
		CYCLE; \
		COMMIT_UNLESS_SAME; \
		READ_TIME(0); \
		loadReg = op->rt; \
		loadValue = (uint32_t) (int32_t) v; \
		NEXT_LOADED; \
	} while (0)
L(Lb): LOAD(int8_t, 0, read8);
L(Lbu): LOAD(uint8_t, 0, read8);
L(Lh): LOAD(int16_t, 1, read16);
L(Lhu): LOAD(uint16_t, 1, read16);
L(Lw): LOAD(uint32_t, 3, read32);

// (a load in flight to the same register is merged into, not written)
#define LOAD_PART(merged) do { \
		ADDRESS(0); \
		uint32_t w, v = T; \
		memcpy(&w, at - (a & 3), 4); \
		int const shift = (a & 3) * 8; \
		CYCLE; \
		if (WAY == LOADED_WAY && loadReg == op->rt) { \
			v = loadValue; \
			c->readFudge = 0; \
		} else { \
			COMMIT; \
		} \
		READ_TIME(0); \
		loadReg = op->rt; \
		loadValue = (merged); \
		NEXT_LOADED; \
	} while (0)
L(Lwl): LOAD_PART((v & (0x00FFFFFFu >> shift)) | (w << (24 - shift)));
L(Lwr): LOAD_PART((v & ~(0xFFFFFFFFu >> shift)) | (w >> shift));
#undef LOAD_PART

#define STORE(type, mask) do { \
		ADDRESS(mask); \
		(void) inScratch; \
		type const v = (type) T; \
		CYCLE; \
		COMMIT; \
		memcpy(at, &v, sizeof v); \
		NEXT; \
	} while (0)
L(Sb): STORE(uint8_t, 0);
L(Sh): STORE(uint16_t, 1);
L(Sw): STORE(uint32_t, 3);
#define STORE_PART(merged) do { \
		ADDRESS(0); \
		(void) inScratch; \
		uint32_t const t = T; \
		int const shift = (a & 3) * 8; \
		uint32_t w; \
		at -= a & 3; \
		memcpy(&w, at, 4); \
		w = (merged); \
		CYCLE; \
		COMMIT; \
		memcpy(at, &w, 4); \
		NEXT; \
	} while (0)
L(Swl): STORE_PART((w & 0xFFFFFF00u << shift) | t >> (24 - shift));
L(Swr): STORE_PART((w & 0x00FFFFFFu >> (24 - shift)) | t << shift);
#undef STORE_PART

#define GTE_USABLE do { if (__builtin_expect(!(c->sr & 0x40000000), 0)) SLOW; } while (0)
#define GTE_WAIT do { if (cycles < c->gteDone) cycles = c->gteDone; } while (0)
L(Gte):
	GTE_USABLE;
	CYCLE;
	COMMIT;
	GTE_WAIT;
	c->gteDone = cycles + GTE_Instruction(op->instr);
	NEXT;
#define FROM_GTE(read) do { \
		GTE_USABLE; \
		CYCLE; \
		COMMIT_UNLESS_SAME; \
		int64_t const wait = c->gteDone > cycles ? c->gteDone - cycles : 0; \
		c->ldAbsorb = (uint8_t) wait; \
		cycles += wait; \
		loadReg = op->rt; \
		loadValue = read(op->rd); \
		NEXT_LOADED; \
	} while (0)
L(Mfc2): FROM_GTE(GTE_ReadDR);
L(Cfc2): FROM_GTE(GTE_ReadCR);
#undef FROM_GTE
#define TO_GTE(write) do { \
		GTE_USABLE; \
		uint32_t const t = T; \
		CYCLE; \
		COMMIT; \
		GTE_WAIT; \
		write(op->rd, t); \
		NEXT; \
	} while (0)
L(Mtc2): TO_GTE(GTE_WriteDR);
L(Ctc2): TO_GTE(GTE_WriteCR);
#undef TO_GTE
L(Lwc2): {
	GTE_USABLE;
	ADDRESS(3);
	uint32_t v;
	memcpy(&v, at, 4);
	CYCLE;
	COMMIT;
	READ_TIME(1);
	GTE_WAIT;
	GTE_WriteDR(op->rt, v);
	// (no load in flight, but what a commit of none leaves has changed)
	op = next;
	next = op + 1;
	if (__builtin_expect(cycles >= limit, 0)) goto leaveNone;
	GO(HIDING_WAY);
}
L(Swc2): {
	GTE_USABLE;
	ADDRESS(3);
	(void) inScratch;
	CYCLE;
	COMMIT;
	GTE_WAIT;
	uint32_t const v = GTE_ReadDR(op->rt);
	memcpy(at, &v, 4);
	NEXT;
}
#undef GTE_USABLE
#undef GTE_WAIT
#undef STORE
#undef LOAD
#undef LOAD_DEVICE
#undef READ_TIME
#undef ADDRESS
#undef ADDRESS_OR
#undef T
#undef S
#undef RESULT
#undef BRANCH
#undef BRANCH_BACK
#undef BRANCH_BY
#undef JUMP
#undef JUMP_TO
#undef JUMP_BACK
#undef NEXT_LOADED
#undef NEXT
#undef ON
#undef GO
#undef COMMIT_UNLESS_SAME
#undef COMMIT
#undef COMMIT_TO
#undef CYCLE
#undef STEP
#undef SLOW

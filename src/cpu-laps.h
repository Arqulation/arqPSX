/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
// Loops that wait, for cpu-loop.h: a game spends much of a frame reading the same word until an interrupt
// changes it, often counting down to a timeout as it does. When every time round has to go the same way until
// the next event, taking the same cycles, the rest of them are done at once, to the cycle: what they'd have
// left in the registers and in memory is worked out, not run. Included by cpu.c.
//
// The proof is a run of the loop on paper (lapRun), each value kept as what it is now and what it gains a time
// round. A loop whose addresses, results and jumps don't hang on a value that changes, or only once it has
// come so far, and that leaves everything gaining what it was said to gain, does the same again and again.
// Then it's timed: once round for real, the load timing the same at both ends.

enum { LAP_LONGEST = 256, LAP_NEVER = -(1 << 30) };

struct LapValue {
	uint32_t now, step;
};
struct LapRun {
	struct LapValue r[35], loaded;  // (loaded: what was loaded last, in flight or not)
	int64_t most;  // the times round it's sure to go the same way
};

// The value moving by step each time round, for as long as it can without passing (or reaching) fixed or wrapping.
static void lapKeepsSide(struct LapRun* l, uint32_t moving, uint32_t step, uint32_t fixed) {
	uint32_t room, speed;
	if (step >> 31) {
		room = moving > fixed ? moving - fixed - 1 : moving < fixed ? moving : 0;
		speed = 0 - step;
	} else {
		room = moving < fixed ? fixed - moving - 1 : moving > fixed ? 0xFFFFFFFF - moving : 0;
		speed = step;
	}
	int64_t const most = (int64_t) (room / speed) + 1;
	if (most < l->most) l->most = most;
}

// a and b compared (their top bits flipped for a signed comparison): the same each time round.
static bool lapCompares(struct LapRun* l, struct LapValue a, struct LapValue b, uint32_t flip) {
	if (a.step && b.step) return false;
	if (a.step) lapKeepsSide(l, a.now ^ flip, a.step, b.now ^ flip);
	if (b.step) lapKeepsSide(l, b.now ^ flip, b.step, a.now ^ flip);
	return true;
}

// Whether a is a register that only an event changes, and that reading leaves as it is: the pads' status, mode,
// control and baud, and the interrupts' status and mask.
static bool lapDevice(struct Psx* p, uint32_t a) {
	uint32_t const physical = a & 0x1FFFFFFF;
	if (a >= 0xC0000000) return false;
	if (physical - 0x1F801070 < 8) return true;
	if (physical < 0x1F801044 || physical >= 0x1F801050) return false;
	// (but the pads' DSR line drops without one)
	if (p->sio.dsrUntil > p->cycles && p->sio.dsrUntil < p->laps.until) p->laps.until = p->sio.dsrUntil;
	return true;
}

// Once round, from the delay slot of the jump back to to: whether it comes to that again. The words it stores
// are laps' (looked up by where they are; stepping only once they're known, the second time).
static bool lapRun(struct Psx* p, struct LapRun* l, uint32_t delay, uint32_t to) {
	struct Cpu* c = &p->cpu;
	struct Laps* laps = &p->laps;
	struct LapValue* const r = l->r;
	uint32_t loadReg = NO_LOAD, pc = delay, next = to;
	bool jumped = true;
	for (int n = 0; n < LAP_LONGEST; n++) {
		uint32_t instr, used;
		if (c->icache[(pc & 0xFFC) >> 2].tag == pc) {
			instr = c->icache[(pc & 0xFFC) >> 2].data;
		} else {
			// (of code run uncached, only the BIOS's)
			uint32_t const physical = pc & 0x1FFFFFFF;
			if ((pc & 3) || physical < 0x800000 || (pc < 0xA0000000 && (c->biu & 0x800))) return false;
			const uint8_t* memory = psxCode(p, physical);
			if (!memory) return false;
			memcpy(&instr, memory, 4);
		}
		if (pc == 0x80030000) return false;
		int const kind = decodeKind(instr, &used);
		bool const wasJump = jumped;
		jumped = isJump(kind);
		if (jumped && wasJump) return false;
		struct LapValue const s = r[instr >> 21 & 31], t = r[instr >> 16 & 31];
		struct LapValue immediate = { (uint32_t) (int32_t) (int16_t) instr, 0 }, result = { 0 }, second = t;
		uint32_t reg = instr >> 26 ? instr >> 16 & 31 : instr >> 11 & 31, after = next + 4, flip = 0;
		bool const steps = s.step || t.step;
		bool taken = false, loads = false;
		switch (kind) {
		case K_Nop: reg = 0; break;
		case K_Sll: case K_Srl: case K_Sra: {
			int const by = instr >> 6 & 31;
			if (t.step) return false;
			result.now = kind == K_Sll ? t.now << by : kind == K_Srl ? t.now >> by : (uint32_t) ((int32_t) t.now >> by);
			break;
		}
		case K_Sllv: case K_Srlv: case K_Srav: {
			int const by = s.now & 31;
			if (steps) return false;
			result.now = kind == K_Sllv ? t.now << by : kind == K_Srlv ? t.now >> by : (uint32_t) ((int32_t) t.now >> by);
			break;
		}
		case K_Addu: result.now = s.now + t.now; result.step = s.step + t.step; break;
		case K_Subu: result.now = s.now - t.now; result.step = s.step - t.step; break;
		case K_Addiu: result.now = s.now + immediate.now; result.step = s.step; break;
		case K_Or:
			// (a move, most often)
			if (steps && instr >> 21 & 31 && instr >> 16 & 31) return false;
			result.now = s.now | t.now;
			result.step = s.step + t.step;
			break;
		case K_And: if (steps) return false; result.now = s.now & t.now; break;
		case K_Xor: if (steps) return false; result.now = s.now ^ t.now; break;
		case K_Nor: if (steps) return false; result.now = ~(s.now | t.now); break;
		case K_Andi: if (s.step) return false; result.now = s.now & (instr & 0xFFFF); break;
		case K_Ori: if (s.step) return false; result.now = s.now | (instr & 0xFFFF); break;
		case K_Xori: if (s.step) return false; result.now = s.now ^ (instr & 0xFFFF); break;
		case K_Lui: result.now = instr << 16; break;
		case K_Slti: case K_Sltiu: second = immediate; // fallthrough
		case K_Slt: case K_Sltu:
			flip = kind == K_Slt || kind == K_Slti ? 0x80000000 : 0;
			if (!lapCompares(l, s, second, flip)) return false;
			result.now = (s.now ^ flip) < (second.now ^ flip);
			break;
		case K_J: case K_Jal:
			taken = true;
			after = (next & 0xF0000000) | (instr & 0x3FFFFFF) << 2;
			reg = kind == K_Jal ? 31 : 0;
			result.now = pc + 8;
			break;
		case K_Jr: case K_Jalr:
			if (s.step) return false;
			taken = true;
			after = s.now;
			reg = kind == K_Jalr ? reg : 0;
			result.now = pc + 8;
			break;
		case K_Beq: case K_Bne:
			if (!lapCompares(l, s, t, 0)) return false;
			reg = 0;
			taken = (s.now == t.now) == (kind == K_Beq);
			break;
		case K_Blez: case K_Bgtz: case K_Bltz: case K_Bgez:
			if (!lapCompares(l, s, (struct LapValue) { 0 }, 0x80000000)) return false;
			reg = 0;
			taken = kind == K_Blez ? (int32_t) s.now <= 0 : kind == K_Bgtz ? (int32_t) s.now > 0 : (kind == K_Bltz) == ((int32_t) s.now < 0);
			break;
		case K_Lb: case K_Lbu: case K_Lh: case K_Lhu: case K_Lw: case K_Sw: {
			uint32_t const a = s.now + immediate.now;
			uint32_t const size = kind == K_Lw || kind == K_Sw ? 4 : kind == K_Lb || kind == K_Lbu ? 1 : 2;
			uint8_t* at = plainMemory(p, a);
			if (!at && scratchpad(a)) at = p->scratch + (a & 0x3FF);
			if (s.step || (a & (size - 1))) return false;
			if (!at) {
				if (kind == K_Sw || !lapDevice(p, a)) return false;
				loads = true;
				int64_t const now = p->cycles;
				result.now = busRead32(p, a & ~3u) >> (a & 3) * 8;
				p->cycles = now;
				if (size < 4) result.now &= size == 2 ? 0xFFFF : 0xFF;
				if (kind == K_Lh) result.now = (uint32_t) (int32_t) (int16_t) result.now;
				if (kind == K_Lb) result.now = (uint32_t) (int32_t) (int8_t) result.now;
				break;
			}
			int k = 0;
			while (k < laps->stores && laps->store[k] != at - (a & 3)) k++;
			if (kind == K_Sw) {
				if (k == laps->stores) {
					if (k == LAP_STORES) return false;
					laps->stores++;
					laps->store[k] = at;
					laps->storeStep[k] = 0;
				}
				laps->stored[k] = t.now;
				laps->storedStep[k] = t.step;
				reg = 0;
				break;
			}
			loads = true;
			if (k < laps->stores) {
				if (size != 4) return false;
				result.now = laps->stored[k];
				result.step = laps->storedStep[k];
			} else if (kind == K_Lw) {
				memcpy(&result.now, at, 4);
			} else if (size == 1) {
				result.now = kind == K_Lb ? (uint32_t) (int32_t) (int8_t) *at : *at;
			} else {
				uint16_t v;
				memcpy(&v, at, 2);
				result.now = kind == K_Lh ? (uint32_t) (int32_t) (int16_t) v : v;
			}
			break;
		}
		default: return false;
		}
		if (jumped && kind >= K_Beq && taken) after = next + (immediate.now << 2);
		r[loads && loadReg == reg ? 0 : loadReg] = l->loaded;
		loadReg = loads ? reg : NO_LOAD;
		if (loads) l->loaded = result;
		else r[reg] = result;
		r[0] = (struct LapValue) { 0 };
		pc = next;
		next = after;
		if (taken && pc == delay && next == to) return true;
	}
	return false;
}

// Whether the loop back to to goes the same way over and over: what it gains each time round is laps'.
static bool lapPlan(struct Psx* p, uint32_t delay, uint32_t to, uint32_t loadValue) {
	struct Laps* laps = &p->laps;
	struct LapRun run;
	run.most = INT64_MAX;
	run.loaded = (struct LapValue) { loadValue, 0 };
	laps->stores = 0;
	for (int i = 0; i < 35; i++) run.r[i] = (struct LapValue) { p->cpu.r[i], 0 };
	if (!lapRun(p, &run, delay, to)) return false;
	// What the first time round gained, then whether the next gains the same
	laps->loadStep = run.loaded.now - loadValue;
	run.loaded = (struct LapValue) { loadValue, laps->loadStep };
	for (int i = 0; i < 35; i++) {
		laps->r[i] = p->cpu.r[i];
		laps->step[i] = run.r[i].now - p->cpu.r[i];
		run.r[i] = (struct LapValue) { p->cpu.r[i], laps->step[i] };
	}
	for (int i = 0; i < laps->stores; i++) {
		uint32_t before;
		memcpy(&before, laps->store[i], 4);
		laps->storeStep[i] = laps->storedStep[i] = laps->stored[i] - before;
		laps->stored[i] = before;
	}
	int const stores = laps->stores;
	if (!lapRun(p, &run, delay, to) || laps->stores != stores || run.loaded.step != laps->loadStep) return false;
	for (int i = 0; i < 35; i++) {
		if (run.r[i].step != laps->step[i]) return false;
	}
	for (int i = 0; i < stores; i++) {
		if (laps->storedStep[i] != laps->storeStep[i]) return false;
	}
	laps->most = run.most;
	return run.most > 2;
}

// At a jump back to to, its delay slot at delay to come and no load in flight: the cycles gone by at once.
static __attribute__((noinline)) int64_t lapSkip(struct Psx* p, uint32_t delay, uint32_t to, uint32_t which, uint32_t* loadValue,
                                                int64_t cycles, int64_t limit) {
	struct Cpu* c = &p->cpu;
	struct Laps* laps = &p->laps;
	uint32_t* const failed = &laps->failed[to >> 2 & 63], mark = to ^ p->eventCount >> 10;
	if (!laps->timing) {
		laps->count = LAP_NEVER;
		if (*failed == mark) return 0;
		p->cycles = cycles;
		laps->until = INT64_MAX;
		if (!lapPlan(p, delay, to, *loadValue)) {
			*failed = mark;
			return 0;
		}
		laps->timing = true;
		laps->count = -1;
		laps->cycles = cycles;
		laps->which = which;
		laps->ldAbsorb = c->ldAbsorb;
		laps->readFudge = c->readFudge;
		memcpy(laps->absorb, c->absorb, sizeof laps->absorb);
		return 0;
	}
	laps->timing = false;
	laps->count = LAP_NEVER;
	int64_t const time = cycles - laps->cycles;
	bool same = laps->which == which && laps->ldAbsorb == c->ldAbsorb && laps->readFudge == c->readFudge &&
	            !memcmp(laps->absorb, c->absorb, sizeof laps->absorb);
	for (int i = 0; i < 35; i++) same &= c->r[i] == laps->r[i] + laps->step[i];
	if (!same || time <= 0) return 0;
	if (limit > laps->until) limit = laps->until;
	int64_t times = (limit - 1 - cycles) / time;
	if (times > laps->most - 1) times = laps->most - 1;
	if (times <= 0) return 0;
	for (int i = 0; i < 35; i++) c->r[i] += (uint32_t) times * laps->step[i];
	*loadValue += (uint32_t) times * laps->loadStep;
	for (int i = 0; i < laps->stores; i++) {
		uint32_t v;
		memcpy(&v, laps->store[i], 4);
		v += (uint32_t) times * laps->storeStep[i];
		memcpy(laps->store[i], &v, 4);
	}
	return times * time;
}

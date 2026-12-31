/* The SPU's samples come out the same however many are made at a time: random settings, keys and
 * sound data, once in batches and once a sample at a time, with the sound and the SPU's state compared.
 * Build: cmake --build build --target spu-batch-test
 * Run: build/spu-batch-test [first program] [programs]
 */
#include "../src/spu.c"

static uint32_t seed;

static uint32_t any(void) {
	seed ^= seed << 13;
	seed ^= seed >> 17;
	seed ^= seed << 5;
	return seed >> 3;
}

static uint32_t below(uint32_t n) { return any() % n; }

static void set(uint32_t address, uint32_t value) { SPU_Write(0, address, (uint16_t) value); }

static uint64_t mix(uint64_t hash, int64_t value) { return (hash ^ (uint64_t) value) * 1099511628211u; }

static uint64_t stateHash(void) {
	uint64_t h = 14695981039346656037u;
	for (size_t i = 0; i < sizeof SPURAM / sizeof *SPURAM; i++) h = mix(h, SPURAM[i]);
	for (int i = 0; i < 24; i++) {
		SPU_Voice const* v = &Voices[i];
		int64_t const of[] = { v->DecodeM1, v->DecodeM2, v->DecodePlayDelay, v->DecodeWritePos, v->DecodeReadPos, v->DecodeAvail,
			v->DecodeFlags, v->DecodeShift, v->DecodeWeight, v->IgnoreSampLA, v->CurPhase, v->CurAddr, v->LoopAddr, v->PreLRSample,
			v->ADSR.EnvLevel, v->ADSR.Divider, v->ADSR.Phase, v->Sweep[0].Current, v->Sweep[0].Divider, v->Sweep[1].Current, v->Sweep[1].Divider };
		for (size_t k = 0; k < sizeof of / sizeof *of; k++) h = mix(h, of[k]);
		for (int k = 0; k < 32; k++) h = mix(h, v->DecodeBuffer[k]);
	}
	for (int side = 0; side < 2; side++) {
		h = mix(mix(h, GlobalSweep[side].Current), GlobalSweep[side].Divider);
		for (int i = 0; i < 128; i++) h = mix(h, RDSB[side][i]);
		for (int i = 0; i < 64; i++) h = mix(h, RUSB[side][i]);
	}
	int64_t const rest[] = { BlockEnd, QuietVoices, QuietZeroed, LFSR, NoiseDivider, NoiseCounter, ReverbCur, RvbResPos, SPUStatus, IRQAsserted, CWA, VoiceOn, VoiceOff };
	for (size_t k = 0; k < sizeof rest / sizeof *rest; k++) h = mix(h, rest[k]);
	return h;
}

// Where a voice may start or loop: the capture buffers, about the reverb's start, the end of the RAM, or anywhere
static uint32_t place(uint32_t reverb) {
	switch (below(8)) {
	case 0: return below(0x140);
	case 1: return reverb - below(0x40);
	case 2: return reverb + below(0x100);
	case 3: return 0xFFFF - below(0x40);
	default: return 0x200 + below(0x6000);
	}
}

enum { STEPS = 500 };

// (one: a sample at a time)
static void program(struct Psx* p, uint32_t number, bool one, uint64_t* hashes) {
	static uint32_t cd[128];
	seed = number * 2654435761u | 1;
	p->mode = number & 1 ? MODE_FAST : MODE_BALANCED;
	psxReset(p);
	for (size_t i = 0; i < sizeof SPURAM / sizeof *SPURAM; i++)
		SPURAM[i] = i & 7 ? any() : below(13) | below(5) << 4 | (below(6) ? 0 : below(8)) << 8;
	uint32_t reverb = 0x8000 + below(0x7000);
	bool const wild = !below(4);  // reverb offsets longer than its buffer
	set(0x180, 0x3FFF);
	set(0x182, 0x3FFF);
	set(0x184, any());
	set(0x186, any());
	set(0x1A2, reverb);
	set(0x1AA, 0xC081);
	set(0x1B0, any());
	set(0x1B2, any());
	for (uint32_t i = 0; i < 32; i++) set(0x1C0 + i * 2, i >= 10 && i < 30 && !wild ? below(0x10000 - reverb) : any());
	uint64_t sound = 0;
	for (int step = 0; step < STEPS; step++) {
		for (uint32_t k = below(6); k-- > 0;) {
			uint32_t const v = below(24), voice = v * 16;
			switch (below(16)) {
			case 0: set(voice, below(3) ? any() & 0x3FFF : any()); break;
			case 1: set(voice + 2, below(3) ? any() & 0x3FFF : any()); break;
			case 2:
			case 3: set(voice + 4, below(5) ? below(0x2400) : any()); break;
			case 4: set(voice + 6, place(reverb)); break;
			case 5: set(voice + 8, below(2) ? any() : any() & 0x3FFF); break;
			case 6: set(voice + 10, below(2) ? any() : any() & 0x5FFF); break;
			case 7: if (!below(3)) set(voice + 14, place(reverb)); break;
			case 8:
			case 9: set(0x188 + (v >> 4) * 2, 1u << (v & 15) | (below(4) ? 0 : any())); break;
			case 10: set(0x18C + (v >> 4) * 2, 1u << (v & 15)); break;
			case 11: set(0x190 + below(2) * 2, below(3) ? 0 : any() & any()); break;
			case 12: set(0x194 + below(2) * 2, below(3) ? 0 : any() & any()); break;
			case 13: set(0x198 + below(2) * 2, any()); break;
			case 14:
				set(0x1A4, below(2) ? below(0x100) : place(reverb));
				set(0x1AA, (below(12) ? 0x8000 : 0) | (below(12) ? 0x4000 : 0) | (any() & 0x3F05) | (below(3) ? 0x80 : 0) | (below(6) ? 0 : 0x40));
				break;
			case 15:
				if (below(6)) {
					set(0x1C0 + below(32) * 2, wild ? any() : below(0x10000 - reverb));
					break;
				}
				reverb = below(3) ? 0x8000 + below(0x7000) : below(0x10000);
				set(0x1A2, reverb);
				break;
			}
		}
		int const n = 1 + below(below(3) ? 100 : 5);
		for (int i = 0; i < n; i++) cd[i] = any() * 7;
		IntermediateBufferPos = 0;
		if (one)
			for (int i = 0; i < n; i++) makeSamples(1, &cd[i]);
		else makeSamples(n, cd);
		for (uint32_t i = 0; i < IntermediateBufferPos; i++) sound = mix(mix(sound, IntermediateBuffer[i][0]), IntermediateBuffer[i][1]);
		hashes[step] = sound;
	}
	hashes[STEPS] = stateHash();
}

static bool same(struct Psx* p, uint32_t number) {
	static uint64_t batches[STEPS + 1], single[STEPS + 1];
	program(p, number, false, batches);
	program(p, number, true, single);
	int step = 0;
	while (step <= STEPS && batches[step] == single[step]) step++;
	if (step > STEPS) return true;
	if (step < STEPS) fprintf(stderr, "FAIL: program %u: the sound differs from step %d\n", number, step);
	else fprintf(stderr, "FAIL: program %u: the state differs at the end\n", number);
	return false;
}

int main(int argc, char** argv) {
	// Rare cases the first hundred don't reach: a voice that falls quiet within a batch, and reverb
	// offsets that wrap to below its buffer
	static uint32_t const rare[] = { 111, 539, 1183, 1221 };
	uint32_t const first = argc > 1 ? strtoul(argv[1], NULL, 0) : 0, count = argc > 2 ? strtoul(argv[2], NULL, 0) : 100;
	struct Psx* p = psxCreate();
	if (!p) return 1;
	uint32_t made = 0, failed = 0;
	for (uint32_t i = first; i < first + count; i++, made++) failed += !same(p, i);
	if (argc < 2)
		for (size_t i = 0; i < sizeof rare / sizeof *rare; i++, made++) failed += !same(p, rare[i]);
	if (!failed) printf("SPU batches: ok, %u programs\n", made);
	return failed != 0;
}

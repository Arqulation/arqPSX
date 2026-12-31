/* The Fast and Balanced modes make the SPU's samples in batches, and on a thread: what a program does
 * between two samples still comes at its own sample, as in the Exact mode.
 * Build: cmake --build build --target spu-timing-test
 * Run: build/spu-timing-test
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/psx.h"

#define CHECK(test, message) do { if (!(test)) { fprintf(stderr, "FAIL: %s mode: %s\n", modes[mode], message); return 1; } } while (0)

enum { SAMPLE = 768, SPU = 0x1F801C00, KEY_ON = SPU + 0x188, KEY_OFF = SPU + 0x18C, ADDRESS = SPU + 0x1A6, DATA = SPU + 0x1A8, CONTROL = SPU + 0x1AA };

static const char* const modes[] = { "Fast", "Balanced", "Exact" };

static struct Psx* machine(int mode) {
	struct Psx* p = psxCreate();
	if (!p) return NULL;
	p->mode = mode;
	psxReset(p);
	spuWrite(p, CONTROL, 0xC000);
	return p;
}

static void destroy(struct Psx* p) {
	gpuFree(p);
	spuFree(p);
	jitFree(p);
	psxDestroy(p);
}

// Time passes as in the machine: the devices only run at the next event they asked for
static void pass(struct Psx* p, int64_t clocks) {
	int64_t const end = p->cycles + clocks;
	while (p->nextEvent <= end) {
		if (p->nextEvent > p->cycles) p->cycles = p->nextEvent;
		p->nextEvent = INT64_MAX;
		cdromRun(p);
	}
	p->cycles = end;
}

// All the voices keyed on and, some samples later, off again: none may sound on. (Only one sample later
// they do in every mode: a voice's start takes no notice of it yet.)
static int keys(int mode) {
	for (int apart = 2; apart <= 40; apart++) {
		struct Psx* p = machine(mode);
		CHECK(p, "a machine");
		// One block that loops, at 0x1000
		spuWrite(p, ADDRESS, 0x1000 / 8);
		for (int i = 0; i < 8; i++) spuWrite(p, DATA, i ? 0x1717 : 0x0604);
		for (uint32_t v = 0; v < 24; v++) {
			uint32_t const voice = SPU + v * 16;
			spuWrite(p, voice, 0x3FFF);
			spuWrite(p, voice + 2, 0x3FFF);
			spuWrite(p, voice + 4, 0x1000);
			spuWrite(p, voice + 6, 0x1000 / 8);
			spuWrite(p, voice + 8, 0x000F);  // up at once, and held there
			spuWrite(p, voice + 10, 0x0000);  // down at once
		}
		pass(p, 100 * SAMPLE + apart * 1000);
		spuWrite(p, KEY_ON, 0xFFFF);
		spuWrite(p, KEY_ON + 2, 0xFF);
		pass(p, apart * SAMPLE);
		spuWrite(p, KEY_OFF, 0xFFFF);
		spuWrite(p, KEY_OFF + 2, 0xFF);
		pass(p, 2000 * SAMPLE);
		for (uint32_t v = 0; v < 24; v++) CHECK(!spuRead(p, SPU + v * 16 + 12), "a voice keyed on and soon off is silent");
		destroy(p);
	}
	return 0;
}

int main(void) {
	for (int mode = MODE_FAST; mode <= MODE_EXACT; mode++) {
		if (keys(mode)) return 1;
	}
	puts("SPU timing: ok");
	return 0;
}

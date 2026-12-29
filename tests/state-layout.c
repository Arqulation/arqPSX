/* Save states have one layout on every build, and the one 32-bit builds saved until 1.4.1 still loads.
 * Build: cmake --build build --target state-layout-test
 * Run: build/state-layout-test
 */
#include "../src/gpu.c"

#define CHECK(test, message) do { if (!(test)) { fprintf(stderr, "FAIL: %s\n", message); return 1; } } while (0)

static struct SaveState layout(struct Gpu* g, uint8_t* data, bool narrow) {
	struct SaveState s = { .data = data, .narrow = narrow };
	gpuFieldsState(g, &s);
	return s;
}

int main(void) {
	// The fields as this build has them in memory: the table leaves none out, and has each in its place
	bool const small = sizeof(void*) == 4;
	uint32_t pos = 0;
	for (int i = 0; i < GPU_FIELDS; i++) {
		const struct GpuField* f = &gpuFields[i];
		pos = gpuFieldAt(pos, f, small);
		CHECK(!f->align || pos == f->at - GPU_STATE, "a field's place");
		pos += f->align ? f->size : sizeof(void*);
	}
	CHECK(pos == GPU_STATE_SIZE, "the GPU part's size");

	for (int mode = 0; mode < 3; mode++) {
		struct Psx* p = psxCreate();
		p->mode = mode == 0 ? MODE_FAST : mode == 1 ? MODE_BALANCED : MODE_EXACT;
		psxReset(p);
		uint32_t v = 1;
		// (numbers of its own in what a load doesn't put into range)
		for (int i = 0; i < 256; i++) p->gpu.clut[i] = (uint16_t) (v = v * 1103515245 + 12345);
		for (int i = 0; i < 32; i++) p->gpu.fifo[i] = v = v * 1103515245 + 12345;
		p->cycles += 1000000;
		p->nextEvent = p->cycles;
		p->gpu.last = p->cycles - 5;
		p->gpu.edgeClock = 0x123456789ll;
		size_t const size = psxStateSize(p), extra = 12;
		uint8_t* first = calloc(1, size + extra);
		uint8_t* old = calloc(1, size + extra);
		uint8_t* again = calloc(1, size + extra);
		CHECK(first && old && again, "memory");
		// (a load brings some numbers into range, so the state compared is one that has been loaded)
		CHECK(psxSaveState(p, first, size) && psxLoadState(p, first, size) && psxSaveState(p, first, size), "a state saved and loaded");
		CHECK(psxStateSizeAt(p, first, size) == size && psxStateSizeAt(p, first, size + extra) == size, "a state known by its layout");
		// The same as a 32-bit build saved it: its GPU part shorter, all else as it was
		uint32_t const wide = (uint32_t) layout(&p->gpu, NULL, false).pos, narrow = (uint32_t) layout(&p->gpu, NULL, true).pos;
		CHECK(wide == narrow + 12, "the layouts' sizes");
		uint8_t* part = malloc(wide);
		layout(&p->gpu, part, false);
		size_t at = 0;
		while (at + wide <= size && memcmp(first + at, part, wide)) at++;
		CHECK(at + wide <= size, "the GPU part in the state");
		memcpy(old, first, at);
		layout(&p->gpu, old + at, true);
		memcpy(old + at + narrow, first + at + wide, size - at - wide);
		size_t const oldSize = size - 12;
		CHECK(psxStateSizeAt(p, old, oldSize) == oldSize, "a 32-bit state known");
		CHECK(psxStateSizeAt(p, old, oldSize + extra) == oldSize, "a 32-bit state known with 12 bytes after it");
		psxReset(p);
		CHECK(psxLoadState(p, old, oldSize) && psxSaveState(p, again, size), "a 32-bit state loaded");
		CHECK(!memcmp(first, again, size), "a 32-bit state loaded gives the same state");
		CHECK(!psxLoadState(p, first, size - 1) && !psxLoadState(p, old, oldSize - 1), "a state cut short is refused");
		free(part);
		free(first);
		free(old);
		free(again);
		gpuFree(p);
		spuFree(p);
		jitFree(p);
		psxDestroy(p);
	}
	puts("PASS: one state layout, and the older 32-bit one loads");
	return 0;
}

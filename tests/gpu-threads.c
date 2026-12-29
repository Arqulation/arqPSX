/* The software renderer draws the same with any number of drawing threads: VRAM, the upscaled VRAM and
 * the picture after random primitives, copies, fills and uploads, many of them reading what the ones
 * before drew, or what they draw themselves.
 * Build: cmake --build build --target gpu-threads-test
 * Run: build/gpu-threads-test [seeds] [primitives]
 */
#include "../src/gpu.c"

static uint64_t rs;
static uint32_t rnd(uint32_t n) {
	rs ^= rs << 13;
	rs ^= rs >> 7;
	rs ^= rs << 17;
	return (uint32_t) (rs >> 20) % n;
}

static uint32_t at(uint32_t x, uint32_t y) { return (x & 0x7FF) | (y & 0x7FF) << 16; }

static void send(struct Psx* p, const uint32_t* w, uint32_t n, int cycles) {
	p->gpu.drawTime = 0;  // (never busy, so that each mode draws all of it)
	gpuGp0Words(p, w, n);
	p->cycles += cycles;
	gpuRun(p);
}

static uint64_t hash(uint64_t h, const void* m, size_t bytes) {
	const uint64_t* q = m;
	for (size_t i = 0; i < bytes / 8; i++) h = (h ^ q[i]) * 1099511628211ull;
	return h;
}

struct Result { uint64_t vram, hires, picture; int threads; };

static struct Result draw(int mode, int scale, int threads, int seed, int prims) {
	static uint32_t up[3 + 512 * 256];
	char n[4];
	snprintf(n, sizeof n, "%d", threads);
	setenv("PSX_GPU_DRAWERS", n, 1);
	rs = 0x9E3779B97F4A7C15ull * (unsigned) seed;
	struct Psx* p = psxCreate();
	p->mode = mode;
	p->gpuWorkers = threads > 1 ? 2 : 1;
	p->softScale = scale;
	psxReset(p);
	bool const deep = seed % 4 == 3;  // a 24-bit picture
	gpuWrite(p, 4, 0x08000001 | (deep ? 0x10 : 0));
	gpuWrite(p, 4, 0x03000000);
	gpuWrite(p, 4, 0x06000000 | 608 | 3168 << 12);
	gpuWrite(p, 4, 0x07000000 | 16 | 256 << 10);
	for (uint32_t half = 0; half < 2; half++) {
		up[0] = 0xA0000000;
		up[1] = at(0, half * 256);
		up[2] = 1024 | 256 << 16;
		for (int i = 0; i < 512 * 256; i++) up[3 + i] = rnd(1u << 31) * 2 + rnd(2);
		send(p, up, 3 + 512 * 256, 100000);
	}
	struct Result r = { 1, 1, 1, p->gpuThread ? p->gpuThread->drawers : 0 };
	uint32_t page = 0, clut = 0;
	for (int k = 0; k < prims; k++) {
		uint32_t w[80], c = 0;
		if (k % 6 == 0) {
			// The drawing area, and a texture page and palette in it about half the time
			uint32_t x = rnd(900), y = rnd(400), x1 = x + 40 + rnd(400), y1 = y + 20 + rnd(300);
			if (x1 > 1023) x1 = 1023;
			if (y1 > 511) y1 = 511;
			page = rnd(2) ? (x >> 6) | (y >> 8) << 4 : rnd(32);
			page |= rnd(4) << 5 | rnd(3) << 7;
			clut = rnd(2) ? ((x + rnd(x1 - x)) >> 4) | (y + rnd(y1 - y)) << 6 : rnd(0x8000);
			w[c++] = 0xE6000000 | rnd(4);
			w[c++] = 0xE1000400 | page | rnd(2) << 9;
			w[c++] = 0xE2000000 | (rnd(2) ? rnd(1 << 20) : 0);
			w[c++] = 0xE3000000 | x | y << 10;
			w[c++] = 0xE4000000 | x1 | y1 << 10;
			w[c++] = 0xE5000000;
			send(p, w, c, 100);
			c = 0;
			if (rnd(8) == 0) gpuWrite(p, 4, 0x05000000 | (rnd(600) & ~1u) | rnd(256) << 10);
		}
		uint32_t x = (p->gpu.clipX0 + rnd(200)) & 1023, y = (p->gpu.clipY0 + rnd(120)) & 511, wide = 1 + rnd(rnd(4) ? 60 : 250), high = 1 + rnd(rnd(4) ? 40 : 200);
		uint32_t kind = rnd(16), color = rnd(2) ? 0x808080 : rnd(1 << 24);
		if (kind < 6) {  // a rectangle
			uint32_t code = 0x60 | rnd(32);
			w[c++] = code << 24 | color;
			w[c++] = at(x, y);
			if (code & 4) w[c++] = clut << 16 | rnd(0x10000);
			if (!(code & 0x18)) w[c++] = at(wide, high);
		} else if (kind < 12) {  // a polygon
			uint32_t code = 0x20 | rnd(32);
			for (uint32_t i = 0; i < (code & 8 ? 4u : 3u); i++) {
				if (i == 0) w[c++] = code << 24 | color;
				else if (code & 0x10) w[c++] = rnd(1 << 24);
				w[c++] = at(x + (i & 1 ? wide : rnd(9)), y + (i & 2 ? high : rnd(9)));
				if (code & 4) w[c++] = (i == 0 ? clut : i == 1 ? page : 0) << 16 | rnd(0x10000);
			}
		} else if (kind == 12) {  // a line
			w[c++] = 0x40000000 | rnd(2) << 25 | color;
			w[c++] = at(x, y);
			w[c++] = at(x + wide, y + high);
		} else if (kind == 13) {  // a fill
			w[c++] = 0x02000000 | color;
			w[c++] = at(rnd(1024), rnd(512));
			w[c++] = at(wide, high);
		} else if (kind == 14) {  // a copy, from or into the drawing area
			bool const from = rnd(2);
			w[c++] = 0x80000000;
			w[c++] = from ? at(x, y) : at(rnd(1024), rnd(512));
			w[c++] = from ? at(rnd(1024), rnd(512)) : at(x, y);
			w[c++] = at(wide, high);
		} else {  // an upload
			uint32_t const rows = 1 + rnd(8);
			w[c++] = 0xA0000000;
			w[c++] = at(x, y);
			w[c++] = at(16, rows);
			for (uint32_t i = 0; i < rows * 8; i++) w[c++] = rnd(1u << 31) * 2;
		}
		send(p, w, c, 20000);
		if (k % 500 == 499 || k == prims - 1) {
			gpuSync(p);
			r.vram = hash(r.vram, gpuVram(p), 1024 * 512 * 2);
			struct GpuThread* t = p->gpuThread;
			if (t && t->hires) {
				r.hires = hash(r.hires, t->hires, (size_t) 1024 * 512 * 2 * (size_t) (scale * scale));
				r.picture = hash(r.picture, t->hiresFrame[0], (size_t) FB_WIDTH * 576 * 4 * (size_t) (scale * scale));
			} else if (t) {
				r.picture = hash(r.picture, t->frame, (size_t) FB_WIDTH * 576 * 4);
			}
		}
	}
	gpuFree(p);
	spuFree(p);
	jitFree(p);
	psxDestroy(p);
	return r;
}

int main(int argc, char** argv) {
	int const seeds = argc > 1 ? atoi(argv[1]) : 4, prims = argc > 2 ? atoi(argv[2]) : 1500;
	int const only = getenv("CFG") ? atoi(getenv("CFG")) : -1;
	static const struct { int mode, scale; const char* name; } set[] = {
		{ MODE_FAST, 1, "Fast 1x" }, { MODE_BALANCED, 1, "Balanced 1x" }, { MODE_FAST, 2, "Fast 2x" }, { MODE_BALANCED, 2, "Balanced 2x" },
		{ MODE_EXACT, 2, "Exact 2x" }, { MODE_FAST, 3, "Fast 3x" }, { MODE_EXACT, 4, "Exact 4x" },
	};
	int failed = 0;
	for (int i = 0; i < (int) (sizeof set / sizeof *set); i++) {
		if (only >= 0 && i != only) continue;
		int vram = 0, hires = 0, picture = 0, runs = 0;
		for (int seed = 1; seed <= seeds; seed++) {
			struct Result one = draw(set[i].mode, set[i].scale, 1, seed, prims);
			for (int n = 2; n <= (set[i].scale > 1 ? DRAWERS : 2); n++) {
				struct Result more = draw(set[i].mode, set[i].scale, n, seed, prims);
				if (more.threads != n) {
					printf("%s: %d drawing threads, not %d\n", set[i].name, more.threads, n);
					return 1;
				}
				runs++;
				vram += more.vram != one.vram;
				hires += more.hires != one.hires;
				picture += more.picture != one.picture;
			}
		}
		printf("%-12s %3d runs: VRAM differs in %d, upscaled VRAM in %d, picture in %d\n", set[i].name, runs, vram, hires, picture);
		failed += vram + hires + picture;
	}
	return failed != 0;
}

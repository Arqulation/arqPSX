/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
// A still picture's state, loaded in a machine just started: its first frame is the one the machine that saved
// it shows next, line for line. Interlaced, a frame draws every other line, and the rest are what the last
// picture left there, which a machine just started doesn't have. In each mode, NTSC and PAL, with and without
// the drawing thread, at 240 lines and 480i.
//
// Build: cmake --build build --target state-picture-test
// Run:   build/state-picture-test
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "psx.h"

#define GP1 0x1F801814

// A machine with nothing to do but show VRAM, each line of it different
static struct Psx* start(int mode, bool pal) {
	struct Psx* p = psxCreate();
	if (!p) exit(2);
	p->mode = mode;
	p->pal = pal;
	psxReset(p);
	static const uint32_t forever[2] = { 0x08004000, 0 };  // j 0x80010000
	memcpy(p->ram + 0x10000, forever, sizeof forever);
	busWrite32(p, 0xFFFE0130, 0x800);
	p->cpu.sr = 0;
	p->cpu.pc = 0x80010000;
	p->cpu.next = p->cpu.pc + 4;
	return p;
}

static void show(struct Psx* p, uint32_t displayMode) {
	uint16_t* vram = (uint16_t*) gpuVram(p);
	for (uint32_t i = 0; i < 1024 * 512; i++) vram[i] = (uint16_t) ((i >> 10) * 61 + (i & 1023) * 7 + 0x421) & 0x7FFF;
	busWrite32(p, GP1, 0x03000000);                      // display on
	busWrite32(p, GP1, 0x05000000);                      // from VRAM's corner
	busWrite32(p, GP1, 0x06000000 | 0xC60 << 12 | 0x260);
	busWrite32(p, GP1, 0x07000000 | (p->pal ? 0x123 : 0x100) << 10 | (p->pal ? 0x23 : 0x10));
	busWrite32(p, GP1, 0x08000000 | displayMode);
}

// The next frame's picture, kept
static uint32_t* picture(struct Psx* p, int* width, int* height) {
	int pitch;
	static int16_t audio[4096 * 2];
	psxRunFrame(p);
	const uint8_t* from = gpuPicture(p, width, height, &pitch);
	spuSamples(audio);
	uint32_t* kept = malloc((size_t) *width * (size_t) *height * 4 + 4);
	for (int y = 0; y < *height; y++) memcpy(kept + y * *width, from + y * pitch, (size_t) *width * 4);
	return kept;
}

int main(void) {
	static const char* const modes[] = { "Exact", "Balanced", "Fast" };
	static const int which[] = { MODE_EXACT, MODE_BALANCED, MODE_FAST };
	int bad = 0;
	setenv("PSX_JIT", "0", 1);
	for (int n = 0; n < 24; n++) {
		bool const pal = n & 1, interlaced = n & 2, thread = n & 4;
		int const mode = which[n >> 3];
		setenv("PSX_GPU_THREAD", thread ? "1" : "0", 1);
		struct Psx* p = start(mode, pal);
		show(p, (interlaced ? 0x27 : 0x01) | (pal ? 8 : 0));
		int w, h, width, height, wrong = 0, lit = 0;
		for (int i = 0; i < 5 + (n >> 1 & 1); i++) free(picture(p, &w, &h));
		size_t const size = psxStateSize(p);
		uint8_t* state = malloc(size);
		psxSaveState(p, state, size);
		uint32_t* goingOn = picture(p, &w, &h);
		gpuFree(p);
		struct Psx* fresh = start(mode, pal);
		if (!psxLoadState(fresh, state, size)) return printf("FAIL: the state doesn't load\n"), 1;
		uint32_t* loaded = picture(fresh, &width, &height);
		if (width != w || height != h) wrong = h;
		else for (int y = 0; y < h; y++) wrong += memcmp(goingOn + y * w, loaded + y * w, (size_t) w * 4) != 0;
		for (int i = 0; i < w * h; i++) lit += (goingOn[i] & 0xFFFFFF) != 0;
		bool const fine = !wrong && lit > w * h / 2 && h > (interlaced ? 400 : 200);
		if (!fine) bad++;
		printf("%s: %s, %s, %s, %s the drawing thread: %dx%d, %d lines differ, %d%% lit\n", fine ? "PASS" : "FAIL", modes[n >> 3], pal ? "PAL" : "NTSC",
		       interlaced ? "480i" : "240 lines", thread ? "with" : "without", w, h, wrong, lit * 100 / (w * h));
		gpuFree(fresh);
		free(state), free(goingOn), free(loaded);
	}
	return bad != 0;
}

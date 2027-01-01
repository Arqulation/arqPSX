/* Copyright (c) 2026 Magnominus
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Generated assets exercise option parsing and the actual controller protocol.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include "psx.h"
#include "disc.h"
#include "disc-ahead.h"
#include "libretro.h"

#define CHECK(c, msg) do { if (!(c)) { fprintf(stderr, "FAIL: %s\n", msg); exit(1); } } while (0)
static char folder[] = "/tmp/arq_psx-cd-speed-XXXXXX";
static const struct retro_core_option_v2_definition* definitions;
static const char *readSpeed = "1x", *seekSpeed = "1x";

static bool environment(unsigned command, void* data) {
	switch (command) {
	case RETRO_ENVIRONMENT_GET_CORE_OPTIONS_VERSION: *(unsigned*) data = 2; return true;
	case RETRO_ENVIRONMENT_SET_CORE_OPTIONS_V2: definitions = ((struct retro_core_options_v2*) data)->definitions; return true;
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY: *(const char**) data = folder; return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE: {
		struct retro_variable* v = data;
		v->value = NULL;
		if (!strcmp(v->key, "arq_psx_cd_read")) v->value = readSpeed;
		else if (!strcmp(v->key, "arq_psx_cd_seek")) v->value = seekSpeed;
		else if (!strcmp(v->key, "arq_psx_bios")) v->value = "Open BIOS";
		else for (const struct retro_core_option_v2_definition* d = definitions; d && d->key; d++) {
			if (!strcmp(d->key, v->key)) { v->value = d->default_value; break; }
		}
		return v->value != NULL;
	}
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
	case RETRO_ENVIRONMENT_SET_MEMORY_MAPS:
	case RETRO_ENVIRONMENT_SET_GEOMETRY: return true;
	default: return false;
	}
}
static void video(const void* p, unsigned w, unsigned h, size_t pitch) {}
static size_t audio(const int16_t* p, size_t n) { return n; }
static void poll(void) {}
static int16_t input(unsigned port, unsigned device, unsigned index, unsigned id) { return 0; }

static void options(const char* exe) {
	retro_set_environment(environment);
	retro_set_video_refresh(video); retro_set_audio_sample_batch(audio);
	retro_set_input_poll(poll); retro_set_input_state(input); retro_init();
	bool read16 = false, old10 = false, instant = false;
	for (const struct retro_core_option_v2_definition* d = definitions; d && d->key; d++) {
		if (!strcmp(d->key, "arq_psx_cd_read")) {
			CHECK(!strcmp(d->default_value, "1x"), "normal read speed remains default");
			for (unsigned i = 0; d->values[i].value; i++) {
				read16 |= !strcmp(d->values[i].value, "16x"); old10 |= !strcmp(d->values[i].value, "10x");
			}
		}
		if (!strcmp(d->key, "arq_psx_cd_seek")) {
			CHECK(!strcmp(d->default_value, "1x"), "normal seek speed remains default");
			for (unsigned i = 0; d->values[i].value; i++) instant |= !strcmp(d->values[i].value, "Instant");
		}
	}
	CHECK(read16 && !old10 && instant, "advertise 16x read and Instant seek, replacing 10x");
	const struct { const char *read, *seek; int readValue, seekValue; } cases[] = {
		{ "1x", "1x", 1, 1 }, { "16x", "Instant", 16, 0 }, { "10x", "16x", 16, 16 }, { "garbage", "garbage", 1, 1 },
	};
	struct retro_game_info game = { exe, NULL, 0, NULL };
	for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
		readSpeed = cases[i].read; seekSpeed = cases[i].seek;
		CHECK(retro_load_game(&game), "load generated content with CD options");
		struct Psx* p = (struct Psx*) ((uint8_t*) retro_get_memory_data(RETRO_MEMORY_SYSTEM_RAM) - offsetof(struct Psx, ram));
		CHECK(p->cdReadSpeed == cases[i].readValue && p->cdSeekSpeed == cases[i].seekValue, "selected options reach controller configuration");
		retro_unload_game();
	}
	retro_deinit();
}

static void step(struct Psx* p, int clocks) { p->cycles += clocks; cdromRun(p); }
static unsigned irq(struct Psx* p) { cdromWrite(p, 0, 1); return cdromRead(p, 3) & 7; }
static void acknowledge(struct Psx* p) {
	while (cdromRead(p, 0) & 0x20) (void) cdromRead(p, 1);
	cdromWrite(p, 0, 1); cdromWrite(p, 3, 0x1f);
}
static void waitIrq(struct Psx* p, unsigned wanted) {
	int64_t end = p->cycles + CPU_HZ * 3;
	while (!irq(p) && p->cycles < end) step(p, 128);
	CHECK(irq(p) == wanted, "controller delivers expected command interrupt without hanging");
}
static void command(struct Psx* p, unsigned cmd, const uint8_t* args, unsigned count) {
	cdromWrite(p, 0, 0);
	for (unsigned i = 0; i < count; i++) cdromWrite(p, 2, args[i]);
	cdromWrite(p, 1, cmd);
	waitIrq(p, 3);
}

static int64_t seek(struct Disc* disc, int speed, unsigned cmd) {
	struct Psx* p = psxCreate(); CHECK(p, "create controller fixture");
	p->disc = disc; p->region = 'A'; p->cdSeekSpeed = speed;
	psxReset(p);
	step(p, CPU_HZ * 2);
	if (irq(p)) acknowledge(p);
	const uint8_t location[] = { 0, 4, 0 };  // sector 150, well inside the generated disc
	command(p, 2, location, 3); acknowledge(p);
	int64_t start = p->cycles;
	command(p, cmd, NULL, 0);
	// A slow guest may leave INT3 pending. Instant must not overwrite it or its payload.
	if (speed == 0) {
		step(p, 50000);
		CHECK(irq(p) == 3 && (cdromRead(p, 0) & 0x20), "Instant retains unread ACK and results until guest acknowledges");
	}
	acknowledge(p);
	waitIrq(p, 2); acknowledge(p);
	int64_t elapsed = p->cycles - start;
	command(p, 1, NULL, 0); acknowledge(p);
	gpuFree(p); spuFree(p); jitFree(p); psxDestroy(p);
	return elapsed;
}


static int64_t readSectors(struct Disc* disc, int speed, uint8_t mode, unsigned consumerDelay, bool discardFirst) {
	struct Psx* p = psxCreate(); CHECK(p, "create read fixture");
	p->disc = disc; p->region = 'A'; p->cdSeekSpeed = 0; p->cdReadSpeed = speed;
	psxReset(p); step(p, CPU_HZ * 2);
	if (irq(p)) acknowledge(p);
	command(p, 0x0e, &mode, 1); acknowledge(p);
	const uint8_t location[] = { 0, 2, 0x20 };  // LBA 20
	command(p, 2, location, 3); acknowledge(p);
	command(p, 6, NULL, 0); acknowledge(p);
	int64_t first = 0, last = 0;
	for (unsigned sector = 20; sector < 24; sector++) {
		waitIrq(p, 1);
		if (sector == 20) first = p->cycles;
		last = p->cycles;
		if (discardFirst && sector == 20) { acknowledge(p); continue; }
		if (consumerDelay) step(p, (int) consumerDelay);
		cdromWrite(p, 0, 0); cdromWrite(p, 3, 0x80);
		uint8_t bytes[2340];
		unsigned size = mode & 0x20 ? 2340 : 2048;
		for (unsigned i = 0; i < size; i++) bytes[i] = cdromRead(p, 2);
		uint8_t* payload = bytes + (mode & 0x20 ? 12 : 0);
		uint32_t number; memcpy(&number, payload, 4);
		CHECK(number == sector, "accelerated reads preserve sector order");
		for (unsigned i = 4; i < 2048; i++) CHECK(payload[i] == (uint8_t) (sector + i), "accelerated reads preserve payload bytes");
		acknowledge(p);
	}
	command(p, 9, NULL, 0); acknowledge(p);
	waitIrq(p, 2); acknowledge(p);
	gpuFree(p); spuFree(p); jitFree(p); psxDestroy(p);
	return last - first;
}

int main(void) {
	setenv("PSX_GPU_THREAD", "0", 1); setenv("PSX_SPU_THREAD", "0", 1);
	CHECK(mkdtemp(folder), "create disposable fixture folder");
	char exe[512], bin[512], cue[512];
	snprintf(exe, sizeof exe, "%s/test.exe", folder);
	snprintf(bin, sizeof bin, "%s/test.bin", folder);
	snprintf(cue, sizeof cue, "%s/test.cue", folder);
	uint8_t header[2048] = "PS-X EXE";
	FILE* f = fopen(exe, "wb"); CHECK(f, "create generated executable");
	CHECK(fwrite(header, 1, sizeof header, f) == sizeof header, "write generated executable"); fclose(f);
	options(exe);
	f = fopen(bin, "wb"); CHECK(f, "create generated disc");
	memset(header, 0, sizeof header);
	for (uint32_t sector = 0; sector < 450; sector++) {
		memcpy(header, &sector, 4);
		for (unsigned i = 4; i < sizeof header; i++) header[i] = (uint8_t) (sector + i);
		CHECK(fwrite(header, 1, sizeof header, f) == sizeof header, "write generated sector");
	}
	fclose(f);
	f = fopen(cue, "w"); CHECK(f, "create cue");
	fputs("FILE \"test.bin\" BINARY\n TRACK 01 MODE1/2048\n INDEX 01 00:00:00\n", f); fclose(f);
	struct Disc* disc = discOpen(cue); CHECK(disc, "open generated disc");
	for (unsigned cmd = 0x15; cmd <= 0x16; cmd++) {
		int64_t normal = seek(disc, 1, cmd), fast = seek(disc, 16, cmd), instant = seek(disc, 0, cmd);
		CHECK(normal > fast && fast > instant, "Instant completes logical and physical seeks faster than 16x and 1x");
		printf("seek %02x cycles: 1x=%lld 16x=%lld Instant=%lld\n", cmd, (long long) normal, (long long) fast, (long long) instant);
	}
	int64_t normalRead = readSectors(disc, 1, 0x80, 0, false), fastRead = readSectors(disc, 16, 0x80, 0, false);
	int64_t audioNormal = readSectors(disc, 1, 0xc0, 0, false), audioFast = readSectors(disc, 16, 0xc0, 0, false);
	CHECK(llabs(normalRead - fastRead * 16) < 4096, "16x data reads deliver sixteen times the sector throughput");
	CHECK(llabs(audioNormal - audioFast) < 256, "XA stream mode retains normal sector pacing at 16x");
	printf("three-sector cycles: 1x=%lld 16x=%lld XA1x=%lld XA16x=%lld\n", (long long) normalRead, (long long) fastRead, (long long) audioNormal, (long long) audioFast);
	int64_t rawNormal = readSectors(disc, 1, 0xa0, 0, false), rawFast = readSectors(disc, 16, 0xa0, 0, false);
	CHECK(llabs(rawNormal - rawFast) < 256, "raw-sector streams retain normal pacing at 16x");
	(void) readSectors(disc, 16, 0x80, 50000, false);
	(void) readSectors(disc, 16, 0x80, 0, true);
	discAheadSet(NULL);
	discClose(disc);
	unlink(exe); unlink(bin); unlink(cue);
	char cache[512]; snprintf(cache, sizeof cache, "%s/arqPSX/cache", folder); rmdir(cache);
	snprintf(cache, sizeof cache, "%s/arqPSX", folder); rmdir(cache); rmdir(folder);
	puts("PASS: CD options, legacy 10x values, seek timing and ACK/completion ordering");
	return 0;
}

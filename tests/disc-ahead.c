/* The sectors read ahead at a seek are the disc's own, whatever comes between the seek and the read:
 * another seek, steps back, a read elsewhere, the same place again, or another disc.
 * Build: cmake --build build --target disc-ahead-test
 * Run: build/disc-ahead-test
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "disc.h"
#include "disc-ahead.h"

enum { SECTORS = 600, SECTOR = 2352 + 96 };

static uint32_t seed = 1;

static uint32_t below(uint32_t n) {
	seed ^= seed << 13;
	seed ^= seed >> 17;
	seed ^= seed << 5;
	return (seed >> 3) % n;
}

static struct Disc* make(const char* folder, int n) {
	char path[256], cue[256];
	snprintf(path, sizeof path, "%s/%d.bin", folder, n);
	FILE* f = fopen(path, "wb");
	if (!f) return NULL;
	for (int i = 0; i < SECTORS * 2352; i++) fputc((int) below(256), f);
	fclose(f);
	snprintf(cue, sizeof cue, "%s/%d.cue", folder, n);
	f = fopen(cue, "w");
	if (!f) return NULL;
	fprintf(f, "FILE \"%d.bin\" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n", n);
	fclose(f);
	struct Disc* disc = discOpen(cue);
	unlink(cue);
	unlink(path);
	return disc;
}

int main(void) {
	char folder[] = "/tmp/disc-ahead-XXXXXX";
	static uint8_t should[2][SECTORS + 20][SECTOR], pw[2][SECTORS + 20][96], got[SECTOR];
	if (!mkdtemp(folder)) return 1;
	struct Disc* discs[2] = { make(folder, 0), make(folder, 1) };
	rmdir(folder);
	if (!discs[0] || !discs[1]) {
		fprintf(stderr, "FAIL: no disc to read\n");
		return 1;
	}
	for (int d = 0; d < 2; d++)
		for (int32_t i = 0; i < SECTORS + 20; i++) {
			discReadRaw(discs[d], i, should[d][i]);
			discReadPw(discs[d], i, pw[d][i]);
		}
	int which = 0, reads = 0;
	int32_t at = 0, back = 0;
	discAheadSet(discs[which]);
	for (int step = 0; step < 60000; step++) {
		switch (below(10)) {
		case 0:
			if (below(20)) break;
			which = !which;
			discAheadSet(below(8) ? discs[which] : NULL);  // (NULL: read as without it)
			break;
		case 1:
		case 2:
		case 3:
			at = (int32_t) below(SECTORS + 20);
			discAheadSeek(at);
			break;
		case 4:
			if (below(2)) discAheadSeek(at);
			else discAheadBack(at, 8, at - (int32_t) below(60));
			back = below(2) ? 8 : 0;
			break;
		case 5: usleep(below(40)); break;
		case 6:
			discAheadPw(discs[which], at, got);
			if (!memcmp(got, pw[which][at], 96)) break;
			fprintf(stderr, "FAIL: step %d: sector %d's subchannel\n", step, at);
			return 1;
		default:
			if (!below(4)) at = (int32_t) below(SECTORS + 20);
			memset(got, 0xAA, sizeof got);
			discAheadRaw(discs[which], at, got);
			reads++;
			if (memcmp(got, should[which][at], SECTOR)) {
				fprintf(stderr, "FAIL: step %d: sector %d\n", step, at);
				return 1;
			}
			if (back && at >= back) at -= back;
			else if (at < SECTORS + 19) at++;
			break;
		}
	}
	// A seek just before the disc is closed
	discAheadSeek(5);
	discAheadSet(NULL);
	discClose(discs[0]);
	discClose(discs[1]);
	printf("Disc read-ahead: ok, %d reads\n", reads);
	return 0;
}

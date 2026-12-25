/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// arcade-sets-test PATH...: each path (a set's zip, or its CHD) found as the sets it could be, the first
// loaded with its parent's and BIOS's zips beside it, and its memories and disc listed. Nothing is run.

#include "arcade/sets.h"

#include <stdio.h>

int main(int argc, char** argv) {
	int failed = 0;
	for (int a = 1; a < argc; a++) {
		const struct ArcSet* found[8];
		int const n = arcSetsIn(argv[a], found, 8);
		printf("%s: %d set%s", argv[a], n, n == 1 ? "" : "s");
		for (int i = 0; i < n; i++) printf(" %s", found[i]->name);
		printf("\n");
		if (!n) {
			failed++;
			continue;
		}
		char problem[512];
		if (!arcGameLoad(found[0], argv[a], NULL, problem, sizeof problem)) {
			printf("  FAILED: %s\n", problem);
			failed++;
			continue;
		}
		printf("  bios %u, disc %s%s%s\n", arcGame.bios, arcGame.discCount ? arcGame.discs[arcGame.discCount - 1] : "(none)", *problem ? "; " : "", problem);
		for (int m = 0; m < arcGame.memories; m++) {
			uint32_t sum = 0;
			for (uint32_t i = 0; i < arcGame.memory[m].size; i++) sum = sum * 31 + arcGame.memory[m].data[i];
			printf("  %-28s %8u bytes  sum %08x\n", arcTags[arcGame.memory[m].tag], arcGame.memory[m].size, sum);
		}
		arcGameUnload();
	}
	return failed != 0;
}

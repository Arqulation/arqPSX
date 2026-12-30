/* A GameShark code of any length is read whole, whatever separates its digits.
 * Build: cmake --build build --target cheat-code-test
 * Run: build/cheat-code-test
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../src/psx.h"

#define CHECK(test, message) do { if (!(test)) { fprintf(stderr, "FAIL: %s\n", message); return 1; } } while (0)

int main(void) {
	struct Psx* p = psxCreate();
	CHECK(p, "a machine");
	static const int lines[] = { 1, 85, 86, 1500 };
	static const char* const forms[] = { "%08X %04X+", "%08x+%04x\n", "%08X%04X", "%08X:%04X; " };
	char* text = malloc(1500 * 24);
	CHECK(text, "memory");
	for (int form = 0; form < 4; form++) {
		for (int n = 0; n < 4; n++) {
			size_t at = 0;
			memset(p->ram + 0x10000, 0, 4096);
			for (int i = 0; i < lines[n]; i++) at += (size_t) sprintf(text + at, forms[form], 0x80010000u + 2 * i, 0xA000u + i);
			CHECK(cheatSet(1, true, text), "a code read");
			cheatApply(p);
			for (int i = 0; i < 2048; i++) {
				int const value = p->ram[0x10000 + 2 * i] | p->ram[0x10001 + 2 * i] << 8;
				CHECK(value == (i < lines[n] ? 0xA000 + i : 0), "every line of a code applied, and no more");
			}
		}
	}
	CHECK(!cheatSet(0, true, "80010000 00") && !cheatSet(0, true, "80010000 00??") && !cheatSet(0, true, "80010000 00XX") && !cheatSet(0, true, ""), "a code that isn't whole refused");
	cheatReset();
	free(text);
	psxDestroy(p);
	puts("cheat codes: ok");
	return 0;
}

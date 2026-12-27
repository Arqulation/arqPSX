/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

// The arcade sets arqPSX knows (src/arcade/sets.inc, made by tools/mksets.py from MAME's lists), and one of them loaded
// from its zip into the memories its board reads.
//
// The tables are shared by every board: a set is a list of memories, a memory a list of files and where
// their bytes go, and a cabinet a list of ports. Sets that have a memory in common share its list, so a
// clone costs only what differs.

#ifndef ARQPSX_ARCADE_SETS_H
#define ARQPSX_ARCADE_SETS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum ArcRomOp {
	ARC_ROM_LOAD,      // the first `length` bytes of a file of `size`
	ARC_ROM_CONTINUE,  // the same file's next `length` bytes
	ARC_ROM_RELOAD,    // the same file from its start again
	ARC_ROM_IGNORE,    // the same file's next `length` bytes passed over
	ARC_ROM_FILL,      // `length` bytes set to `crc`
	ARC_ROM_COPY,      // `length` bytes from offset `crc` of the memory whose tag is `name`
	ARC_ROM_DISC,      // a disc image instead: `name` is its name in arcStrings, `crc` the start of its SHA-1
};

enum {
	ARC_ROM_SWAP = 1,     // each group's bytes the other way round
	ARC_ROM_NODUMP = 2,   // never read out of a board
	ARC_ROM_BADDUMP = 4,  // known to be read out badly
};

// Bytes go to `offset` in the memory, `group` at a time, with `skip` passed over after each group.
struct ArcRom {
	uint32_t crc;
	uint32_t name;    // the CRC-32 of the file's name in lower case
	uint32_t offset, length, size;
	uint8_t op, group, skip, flags;
	uint8_t bios;     // 0 for every system BIOS, n+1 for only system BIOS n
};

struct ArcRegion {
	uint32_t size, first;  // first: in arcRoms
	uint16_t count;
	uint8_t tag;           // in arcTags
	uint8_t fill;
	uint8_t optional;      // nothing the emulation needs: missing files are no problem
};

enum {
	ARC_SET_NOT_WORKING = 1,  // MAME lists it as not working
	ARC_SET_IMPERFECT = 2,    // MAME lists its picture as imperfect
};

struct ArcSet {
	const char* name;     // the zip's name (no title: none are kept in the repository)
	const char* maker;
	const char* machine;  // which variant of its board it runs on, by MAME's name for it
	const char* init;     // what is done to it at load, by MAME's name for it ("" for nothing)
	uint32_t firstRegion;
	int16_t parent;       // in arcSets, -1 for none
	uint16_t year;        // 0 when it isn't known
	uint16_t inputs;      // in arcInputs
	uint8_t board;        // enum ArcBoardId
	uint8_t regions;
	uint8_t rotate;       // quarter turns, counterclockwise
	uint8_t flags;
	uint8_t bios;         // the system BIOS it starts with
};

// What a cabinet's port bits are wired to
enum ArcFieldKind {
	ARC_FIELD_FIXED,      // nothing: always `value`
	ARC_FIELD_UP, ARC_FIELD_DOWN, ARC_FIELD_LEFT, ARC_FIELD_RIGHT,
	ARC_FIELD_BUTTON,     // `number` from 1
	ARC_FIELD_START, ARC_FIELD_COIN, ARC_FIELD_SERVICE,  // `number` from 1
	ARC_FIELD_TEST,       // the service mode switch
	ARC_FIELD_SELECT,
	ARC_FIELD_DIP,        // a DIP switch: `name` and its settings
	ARC_FIELD_DIAL,       // a count that goes up as it turns right
	ARC_FIELD_POSITION,   // a switch of `number` positions
	ARC_FIELD_DEVICE,     // a chip's output line, the board's to answer
	ARC_FIELD_UP2, ARC_FIELD_DOWN2, ARC_FIELD_LEFT2, ARC_FIELD_RIGHT2,  // a second lever
	ARC_FIELD_STICK_X, ARC_FIELD_STICK_Y,  // an analog stick or wheel: a value across the field
	ARC_FIELD_GUN_X, ARC_FIELD_GUN_Y,      // where a light gun points
	ARC_FIELD_MOUSE_X, ARC_FIELD_MOUSE_Y,  // counts that go up and down as it moves
	ARC_FIELD_TRACKBALL_X, ARC_FIELD_TRACKBALL_Y,
	ARC_FIELD_PADDLE, ARC_FIELD_PEDAL, ARC_FIELD_BRAKE,
	ARC_FIELD_TRIGGER,    // a lever with its rest in the middle: speeds up one way and brakes the other
	ARC_FIELD_KEY,        // a mahjong panel's key: `number` is one of enum ArcKey
};

enum ArcKey {
	ARC_KEY_A, ARC_KEY_N = 13, ARC_KEY_KAN, ARC_KEY_PON, ARC_KEY_CHI, ARC_KEY_REACH, ARC_KEY_RON, ARC_KEYS
};

struct ArcField {
	uint32_t mask;
	uint32_t value;      // at rest (for a DIP switch, as the cabinet is delivered)
	uint16_t name;       // in arcStrings, 0 for none
	uint16_t first;      // a DIP switch's settings, in arcSettings
	uint8_t settings;
	uint8_t kind, player, number;
};

struct ArcSetting {
	uint32_t value;
	uint16_t name;
};

struct ArcPort {
	uint16_t tag;        // in arcStrings
	uint16_t first;      // in arcFields
	uint8_t count;
};

struct ArcInputList {
	uint16_t first;      // in arcPorts
	uint8_t count;
};

enum ArcBoardId { ARC_BOARD_NONE, ARC_BOARD_SYS573, ARC_BOARD_NAMCOS11, ARC_BOARD_NAMCOS12, ARC_BOARD_ZN, ARC_BOARD_TWINKLE, ARC_BOARD_KONAMIGV, ARC_BOARD_NAMCOS10, ARC_BOARD_KONAMIGQ, ARC_BOARDS };

extern const struct ArcSet arcSets[];
extern const int arcSetCount;
extern const struct ArcRegion arcRegions[];
extern const struct ArcRom arcRoms[];
extern const char* const arcTags[];
extern const struct ArcInputList arcInputs[];
extern const struct ArcPort arcPorts[];
extern const struct ArcField arcFields[];
extern const struct ArcSetting arcSettings[];
extern const char* const arcStrings[];

struct ArcMemory {
	uint8_t* data;
	uint32_t size;
	uint8_t tag;
};

enum { ARC_MEMORIES = 48, ARC_DISCS = 3 };

struct ArcGame {
	const struct ArcSet* set;
	struct ArcMemory memory[ARC_MEMORIES];
	int memories;
	int renamed;    // files found by their name whose checksum isn't the listed one
	int badDumps;
	unsigned bios;  // the system BIOS loaded
	// Its disc images' paths, in the order they're used: those that install it, then the one it runs with
	char discs[ARC_DISCS][4096];
	int discCount;
	char unitDisc[4096];  // that of the box that links its cabinets, which has its own drive ("": none)
	bool unitStandIn;     // it is another version's, as its own was never dumped
};

extern struct ArcGame arcGame;

// The sets a file could be: those whose files are all in it, or in the zips its set shares. `path` is a
// zip, a 7z or a disc image. Fills found with up to most of them, the one the file is named after first, and gives how
// many there are.
int arcSetsIn(const char* path, const struct ArcSet** found, int most);
// The set with this name, NULL for none.
const struct ArcSet* arcSetNamed(const char* name);
// Loads a set from path, with the zips of its parents and of shared chips beside it or in systemFolder.
// False with the reason in problem, which otherwise holds anything odd about it, or nothing.
bool arcGameLoad(const struct ArcSet* set, const char* path, const char* systemFolder, char* problem, size_t size);
void arcGameUnload(void);
// The loaded game's memory with this tag, NULL for none.
struct ArcMemory* arcMemory(const char* tag);
// A file that a chip on the board brings (not in the set's list): from the set's zips, or from `zip` beside
// them or in the system folder. malloc'd, NULL when it isn't there.
uint8_t* arcChipFile(const char* zip, uint32_t crc, uint32_t size);

#endif

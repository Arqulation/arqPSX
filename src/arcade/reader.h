/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_READER_H
#define ARC_READER_H
#include <stdbool.h>
#include <stdint.h>

// The memory card reader of some dance and guitar cabinets, on the board's JVS port (JAMMA's serial bus for a
// cabinet's parts): two slots for a player's own PlayStation cards, with a security plate at its side
struct Reader;
struct Memcard;
struct SaveState;
struct Reader* readerCreate(struct Memcard* cards);
void readerFree(struct Reader* r);
void readerReset(struct Reader* r);
void readerWrite(struct Reader* r, uint16_t v);
uint16_t readerRead(struct Reader* r);
// Whether a reply waits, and whether the bus's sense line says it has an address
bool readerReady(const struct Reader* r);
bool readerAddressed(const struct Reader* r);
void readerState(struct Reader* r, struct SaveState* s);

#endif

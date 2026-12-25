/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARC_DIGITAL_H
#define ARC_DIGITAL_H
#include <stdbool.h>
#include <stdint.h>

// System 573's digital sound board (GX894-PWB(B)A): 32 MB of memory that the game fills with scrambled MP3
// data, a gate array that unscrambles it into an MP3 decoder (MAS3507D) and counts the samples played, a
// serial number, and the cabinet's lamps.
struct Digital;
struct Digital* digitalCreate(const uint8_t id[8], bool simpleScramble);
void digitalFree(struct Digital* d);
void digitalReset(struct Digital* d, int64_t now);
// Its registers, `a` from 0 to 0xFE. The outputs (8 of 4 bits) are kept: digitalOutput gives one.
uint16_t digitalRead(struct Digital* d, int64_t now, uint32_t a);
void digitalWrite(struct Digital* d, int64_t now, uint32_t a, uint16_t v);
struct SaveState;
void digitalState(struct Digital* d, struct SaveState* s, int64_t now);
int digitalOutput(const struct Digital* d, int n);
// Adds n samples of its sound
void digitalAudio(struct Digital* d, int64_t now, int16_t* samples, int n);

#endif

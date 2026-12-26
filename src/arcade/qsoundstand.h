/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQCADE_QSOUNDSTAND_H
#define ARQCADE_QSOUNDSTAND_H

#include <stdint.h>

// Fills dsp, the words of QSound's program ROM, with tables of our own where the core reads some, for players
// without the chip's dump
void qsoundStandIn(uint16_t dsp[0x1000]);

#endif

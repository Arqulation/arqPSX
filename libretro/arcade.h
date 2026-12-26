/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ARQ_PSX_ARCADE_H
#define ARQ_PSX_ARCADE_H
#include "libretro.h"

#include <stdbool.h>
#include <stddef.h>

struct Psx;

// The arcade boards for the frontend: an arcade set (its zip, or its disc's image in the folder of its name)
// put on its board, the cabinet's controls on the pads, and what the board keeps in files of the save folder.

// Whether path is an arcade set's
bool arcadeIs(const char* path);
// Starts it on p. False with the reason in text, which otherwise holds what to tell the player, or nothing.
bool arcadeLoad(struct Psx* p, const char* path, retro_environment_t environment, char* text, size_t size);
void arcadeUnload(struct Psx* p);
// Names the cabinet's controls for the frontend. dpad: the left stick is a joystick too, where it has no work of its own
void arcadeControls(retro_environment_t environment, bool dpad);
void arcadeInput(struct Psx* p, retro_environment_t environment, retro_input_state_t state, bool dpad);
// After each frame: saves what has changed and settled
void arcadeFrame(struct Psx* p, retro_log_printf_t log);
// The picture's turn, quarters counterclockwise
unsigned arcadeRotation(void);

#endif

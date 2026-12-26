/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade.h"

#include "arcade/board.h"
#include "arcade/namcos11.h"
#include "arcade/sets.h"
#include "arcade/sys573.h"
#include "arcade/twinkle.h"
#include "psx.h"
#include "stickdpad.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static char settingsPath[4096], flashPath[4096];
static bool settingsFailed, flashFailed;
static uint8_t knobs[2];
static bool knobWas[2][2];
static float turned[2];     // the part of a step that a turntable has gone
static float aim[2][2];  // where each gun points, 0 to 1 across and down
static bool clicks[2];  // whether the cabinet has buttons on player 1's L3 and R3, else the service and test switches

static const struct ArcSet* setOf(const char* path) {
	const struct ArcSet* found[1];
	return arcSetsIn(path, found, 1) ? found[0] : NULL;
}

bool arcadeIs(const char* path) {
	const char* dot = strrchr(path, '.');
	return dot && (!strcasecmp(dot, ".zip") || !strcasecmp(dot, ".7z") || !strcasecmp(dot, ".chd")) && setOf(path);
}

// The time the cabinet's clock shows, the player's own
static int64_t localTime(void) {
	time_t const now = time(NULL);
	struct tm t;
	if (!localtime_r(&now, &t)) return (int64_t) now;
	return (int64_t) timegm(&t);
}

bool arcadeLoad(struct Psx* p, const char* path, retro_environment_t environment, char* text, size_t size) {
	const char* folder = NULL;
	if (!environment(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &folder)) folder = NULL;
	const struct ArcSet* set = setOf(path);
	if (!set || !arcGameLoad(set, path, folder, text, size) || !boardStart(p, text, size)) {
		arcGameUnload();
		return false;
	}
	settingsPath[0] = flashPath[0] = 0;
	settingsFailed = flashFailed = false;
	memset(knobs, 0, sizeof knobs);
	turned[0] = turned[1] = 0;
	for (int i = 0; i < 4; i++) aim[i / 2][i & 1] = 0.5f;
	bool kept = false;
	folder = NULL;
	if (environment(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &folder) && folder) {
		snprintf(settingsPath, sizeof settingsPath, "%s/%s.nv", folder, set->name);
		snprintf(flashPath, sizeof flashPath, "%s/%s.flash", folder, set->name);
		kept = boardLoadSettings(p, settingsPath);
		boardLoadFlash(p, flashPath);
	}
	boardClock(p, localTime());
	if (p->sys573 && sys573Blank(p) && arcGame.discCount) {
		snprintf(text, size, "First start: the game installs itself from its disc, which takes a few minutes. Press the test switch (R3) when it asks, and Restart when it says to turn the power off");
	}
	if (p->twinkle && !kept) {
		snprintf(text, size, "First start: the game's memory is empty. Press Start when it offers BACKUP CLEAR; an older game has that in its test menu (R3), then exit from there");
	}
	return true;
}

static void save(struct Psx* p, retro_log_printf_t log) {
	if (settingsPath[0] && !settingsFailed && boardSettingsDirty(p) && !boardSaveSettings(p, settingsPath)) {
		settingsFailed = true;
		if (log) log(RETRO_LOG_ERROR, "arqPSX: can't write %s\n", settingsPath);
	}
	if (flashPath[0] && !flashFailed && boardFlashDirty(p) && !boardSaveFlash(p, flashPath)) {
		flashFailed = true;
		if (log) log(RETRO_LOG_ERROR, "arqPSX: can't write %s\n", flashPath);
	}
}

void arcadeFrame(struct Psx* p, retro_log_printf_t log) {
	// (the flash once an install has stopped writing for 5 seconds, the settings after 2; both when it's closed)
	if (boardFlashDirty(p) > CPU_HZ * 5LL || (!boardFlashDirty(p) && boardSettingsDirty(p) > CPU_HZ * 2LL)) save(p, log);
}

void arcadeUnload(struct Psx* p) {
	save(p, NULL);
	boardStop(p);
	arcGameUnload();
}

unsigned arcadeRotation(void) {
	return arcGame.set ? arcGame.set->rotate & 3 : 0;
}

// --- the controls

static const unsigned buttonIds[10] = {
	RETRO_DEVICE_ID_JOYPAD_B, RETRO_DEVICE_ID_JOYPAD_A, RETRO_DEVICE_ID_JOYPAD_Y, RETRO_DEVICE_ID_JOYPAD_X, RETRO_DEVICE_ID_JOYPAD_L,
	RETRO_DEVICE_ID_JOYPAD_R, RETRO_DEVICE_ID_JOYPAD_L2, RETRO_DEVICE_ID_JOYPAD_R2, RETRO_DEVICE_ID_JOYPAD_L3, RETRO_DEVICE_ID_JOYPAD_R3,
};
static const uint32_t buttonBits[10] = {
	SYS573_BUTTON1, SYS573_BUTTON2, SYS573_BUTTON3, SYS573_BUTTON4, SYS573_BUTTON5, SYS573_BUTTON6,
	SYS573_BUTTON7, SYS573_BUTTON8, SYS573_BUTTON9, SYS573_BUTTON10,
};
// (a second lever's directions are on the face buttons)
static const struct { unsigned id; uint32_t bit; } others[] = {
	{ RETRO_DEVICE_ID_JOYPAD_UP, SYS573_UP }, { RETRO_DEVICE_ID_JOYPAD_DOWN, SYS573_DOWN },
	{ RETRO_DEVICE_ID_JOYPAD_LEFT, SYS573_LEFT }, { RETRO_DEVICE_ID_JOYPAD_RIGHT, SYS573_RIGHT },
	{ RETRO_DEVICE_ID_JOYPAD_START, SYS573_START }, { RETRO_DEVICE_ID_JOYPAD_SELECT, SYS573_COIN },
	{ RETRO_DEVICE_ID_JOYPAD_X, SYS573_UP2 }, { RETRO_DEVICE_ID_JOYPAD_B, SYS573_DOWN2 },
	{ RETRO_DEVICE_ID_JOYPAD_Y, SYS573_LEFT2 }, { RETRO_DEVICE_ID_JOYPAD_A, SYS573_RIGHT2 },
};

static bool isAnalog(int kind) {
	return kind == ARC_FIELD_PADDLE || kind == ARC_FIELD_PEDAL || kind == ARC_FIELD_BRAKE || kind == ARC_FIELD_STICK_X || kind == ARC_FIELD_STICK_Y;
}

static bool stickUsed[4];  // a wheel, a rod or a gun is on the left stick

void arcadeControls(retro_environment_t environment, bool dpad) {
	static struct retro_input_descriptor list[176];
	static char names[160][32];
	int n = 0;
	bool seen[4][16][3];
	memset(seen, 0, sizeof seen);
	memset(clicks, 0, sizeof clicks);
	memset(stickUsed, 0, sizeof stickUsed);
	const struct ArcInputList* in = &arcInputs[arcGame.set->inputs];
	for (int i = in->first; i < in->first + in->count; i++) {
		for (int k = arcPorts[i].first; k < arcPorts[i].first + arcPorts[i].count; k++) {
			const struct ArcField* f = &arcFields[k];
			unsigned device = RETRO_DEVICE_JOYPAD, index = 0, id = 16;
			const char* name = NULL;
			if (arcGame.set->board == ARC_BOARD_TWINKLE && f->kind == ARC_FIELD_STICK_Y) continue;  // (its volumes: always all the way up)
			switch (f->kind) {
			case ARC_FIELD_TRACKBALL_X: device = RETRO_DEVICE_ANALOG; id = RETRO_DEVICE_ID_ANALOG_X; break;
			case ARC_FIELD_UP: id = RETRO_DEVICE_ID_JOYPAD_UP; name = "Up"; break;
			case ARC_FIELD_DOWN: id = RETRO_DEVICE_ID_JOYPAD_DOWN; name = "Down"; break;
			case ARC_FIELD_LEFT: id = RETRO_DEVICE_ID_JOYPAD_LEFT; name = "Left"; break;
			case ARC_FIELD_RIGHT: id = RETRO_DEVICE_ID_JOYPAD_RIGHT; name = "Right"; break;
			case ARC_FIELD_UP2: id = RETRO_DEVICE_ID_JOYPAD_X; name = "Right Up"; break;
			case ARC_FIELD_DOWN2: id = RETRO_DEVICE_ID_JOYPAD_B; name = "Right Down"; break;
			case ARC_FIELD_LEFT2: id = RETRO_DEVICE_ID_JOYPAD_Y; name = "Right Left"; break;
			case ARC_FIELD_RIGHT2: id = RETRO_DEVICE_ID_JOYPAD_A; name = "Right Right"; break;
			case ARC_FIELD_START: id = RETRO_DEVICE_ID_JOYPAD_START; name = "Start"; break;
			case ARC_FIELD_COIN: id = RETRO_DEVICE_ID_JOYPAD_SELECT; name = "Coin"; break;
			case ARC_FIELD_BUTTON: if (f->number >= 1 && f->number <= 10) id = buttonIds[f->number - 1]; break;
			case ARC_FIELD_PADDLE: device = RETRO_DEVICE_ANALOG; id = RETRO_DEVICE_ID_ANALOG_X; name = "Wheel"; break;
			case ARC_FIELD_PEDAL: device = RETRO_DEVICE_ANALOG; index = RETRO_DEVICE_INDEX_ANALOG_BUTTON; id = RETRO_DEVICE_ID_JOYPAD_R2; name = "Pedal"; break;
			case ARC_FIELD_BRAKE: device = RETRO_DEVICE_ANALOG; index = RETRO_DEVICE_INDEX_ANALOG_BUTTON; id = RETRO_DEVICE_ID_JOYPAD_L2; name = "Brake Pedal"; break;
			case ARC_FIELD_STICK_X: device = RETRO_DEVICE_ANALOG; id = RETRO_DEVICE_ID_ANALOG_X; name = "Rod X"; break;
			case ARC_FIELD_STICK_Y: device = RETRO_DEVICE_ANALOG; id = RETRO_DEVICE_ID_ANALOG_Y; name = "Rod Y"; break;
			case ARC_FIELD_MOUSE_Y: device = RETRO_DEVICE_ANALOG; index = RETRO_DEVICE_INDEX_ANALOG_RIGHT; id = RETRO_DEVICE_ID_ANALOG_Y; name = "Reel"; break;
			case ARC_FIELD_GUN_X: device = RETRO_DEVICE_ANALOG; id = RETRO_DEVICE_ID_ANALOG_X; name = "Aim X"; break;
			case ARC_FIELD_GUN_Y: device = RETRO_DEVICE_ANALOG; id = RETRO_DEVICE_ID_ANALOG_Y; name = "Aim Y"; break;
			case ARC_FIELD_DIAL: id = RETRO_DEVICE_ID_JOYPAD_R2; name = "Effect Knob"; break;
			}
			int const slot = device == RETRO_DEVICE_JOYPAD ? 0 : index == RETRO_DEVICE_INDEX_ANALOG_RIGHT ? 2 : 1;
			if (id > 15 || f->player > 3 || seen[f->player][id][slot] || n == 155) continue;
			seen[f->player][id][slot] = true;
			if (slot == 1 && index == RETRO_DEVICE_INDEX_ANALOG_LEFT) stickUsed[f->player] = true;
			if (!f->player && device == RETRO_DEVICE_JOYPAD && (id == RETRO_DEVICE_ID_JOYPAD_L3 || id == RETRO_DEVICE_ID_JOYPAD_R3)) clicks[id == RETRO_DEVICE_ID_JOYPAD_R3] = true;
			if (f->name) name = arcStrings[f->name];
			if (name) snprintf(names[n], sizeof names[n], "%s", name);
			else snprintf(names[n], sizeof names[n], "Button %d", f->number);
			list[n] = (struct retro_input_descriptor) { f->player, device, index, id, names[n] };
			n++;
			if (f->kind == ARC_FIELD_TRACKBALL_X) {  // (a turntable: the D-pad turns it too)
				list[n++] = (struct retro_input_descriptor) { f->player, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Turntable Left" };
				list[n++] = (struct retro_input_descriptor) { f->player, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Turntable Right" };
			}
		}
	}
	if (!clicks[0]) list[n++] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L3, "Service" };
	if (!clicks[1]) list[n++] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R3, "Test Switch" };
	for (unsigned port = 0; port < 4 && dpad; port++) {
		if (stickUsed[port]) continue;
		static const unsigned ways[2][2] = { { RETRO_DEVICE_ID_JOYPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_RIGHT }, { RETRO_DEVICE_ID_JOYPAD_UP, RETRO_DEVICE_ID_JOYPAD_DOWN } };
		for (int y = 0; y < 2; y++) {
			if (!seen[port][ways[y][0]][0] && !seen[port][ways[y][1]][0]) continue;
			list[n++] = (struct retro_input_descriptor) { port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, y ? RETRO_DEVICE_ID_ANALOG_Y : RETRO_DEVICE_ID_ANALOG_X, y ? "Up / Down" : "Left / Right" };
		}
	}
	list[n] = (struct retro_input_descriptor) { 0 };
	environment(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, list);
}

// From -1 to 1 along an axis, a little around its middle left out; the D-pad goes all the way
static float axis(retro_input_state_t state, unsigned port, unsigned index, unsigned id, unsigned less, unsigned more) {
	float v = (float) state(port, RETRO_DEVICE_ANALOG, index, id) / 32767.0f;
	if (v > -0.08f && v < 0.08f) v = 0;
	if (state(port, RETRO_DEVICE_JOYPAD, 0, less)) v = -1;
	if (state(port, RETRO_DEVICE_JOYPAD, 0, more)) v = 1;
	return v < -1 ? -1 : v;
}

// A light gun, or the left stick moving where it points. Gives whether the gun's trigger is held
static bool gun(struct Psx* p, retro_input_state_t state, unsigned port) {
	float const x = axis(state, port, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, RETRO_DEVICE_ID_JOYPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_RIGHT);
	float const y = axis(state, port, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y, RETRO_DEVICE_ID_JOYPAD_UP, RETRO_DEVICE_ID_JOYPAD_DOWN);
	int const atX = state(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SCREEN_X), atY = state(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SCREEN_Y);
	if (x != 0 || y != 0) {
		aim[port][0] += x * 0.02f, aim[port][1] += y * 0.02f;
	} else if ((atX || atY) && !state(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN)) {
		aim[port][0] = ((float) atX + 32768) / 65535, aim[port][1] = ((float) atY + 32768) / 65535;
	}
	for (int k = 0; k < 2; k++) aim[port][k] = aim[port][k] < 0 ? 0 : aim[port][k] > 1 ? 1 : aim[port][k];
	// (a ZN board's games are reloaded by a shot beside the screen)
	bool const reloads = state(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_RELOAD) != 0;
	if (p->zn && (reloads || state(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN)) && x == 0 && y == 0) boardGun(p, (int) port, -1, -1);
	else boardGun(p, (int) port, aim[port][0], aim[port][1]);
	return reloads || state(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_TRIGGER) != 0;
}

void arcadeInput(struct Psx* p, retro_input_state_t state, bool dpad) {
	bool const guns = boardHasGuns(p);
	for (unsigned port = 0; port < 4; port++) {
		uint32_t held = 0;
		for (int i = 0; i < 10; i++) if (state(port, RETRO_DEVICE_JOYPAD, 0, buttonIds[i])) held |= buttonBits[i];
		for (size_t i = 0; i < sizeof others / sizeof *others; i++) if (state(port, RETRO_DEVICE_JOYPAD, 0, others[i].id)) held |= others[i].bit;
		if (dpad && !stickUsed[port] && !(guns && port < 2)) {
			unsigned const ways = stickDpadHeld(state, port);
			for (int i = 0; i < 4; i++) if (ways >> others[i].id & 1) held |= others[i].bit;
		}
		if (!port) {
			if (!clicks[0] && (held & SYS573_BUTTON9)) held |= SYS573_SERVICE;
			if (!clicks[1] && (held & SYS573_BUTTON10)) held |= SYS573_TEST;
		}
		if (guns && port < 2) {
			if (gun(p, state, port)) held |= SYS573_BUTTON1;
			if (state(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_AUX_A)) held |= SYS573_BUTTON2;
			if (state(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_START)) held |= SYS573_START;
			if (state(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SELECT)) held |= SYS573_COIN;
		}
		boardInput(p, (int) port, held);
	}
	const struct ArcInputList* in = &arcInputs[arcGame.set->inputs];
	for (int i = in->first; i < in->first + in->count; i++) {
		const char* tag = arcStrings[arcPorts[i].tag];
		for (int k = arcPorts[i].first; k < arcPorts[i].first + arcPorts[i].count; k++) {
			const struct ArcField* f = &arcFields[k];
			unsigned const port = f->player;
			if (f->kind == ARC_FIELD_TRACKBALL_X && p->twinkle && port < 2) {
				float v = (float) state(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X) / 32767.0f;
				if (v > -0.08f && v < 0.08f) v = 0;
				turned[port] += v * 8;
				int const steps = (int) turned[port];
				turned[port] -= (float) steps;
				twinkleTurn(p, (int) port, steps);
			} else if (f->kind == ARC_FIELD_MOUSE_Y) {
				float v = axis(state, port, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y, RETRO_DEVICE_ID_JOYPAD_L2, RETRO_DEVICE_ID_JOYPAD_R2);
				sys573Reel(p, (int) (v * 24));
			} else if (f->kind == ARC_FIELD_DIAL && port < 2) {
				for (int way = 0; way < 2; way++) {
					bool const on = state(port, RETRO_DEVICE_JOYPAD, 0, way ? RETRO_DEVICE_ID_JOYPAD_R2 : RETRO_DEVICE_ID_JOYPAD_L2);
					if (on && !knobWas[port][way]) knobs[port] = (uint8_t) ((knobs[port] + (way ? 1 : 3)) & 3);
					knobWas[port][way] = on;
				}
				sys573Knob(p, (int) port, knobs[port]);
			} else if (isAnalog(f->kind) && (!strncmp(tag, "analog", 6) || !strncmp(tag, "ADC", 3))) {
				float v;
				int low, high;
				// (what the cabinets' own turn between, by MAME's notes)
				if (f->kind == ARC_FIELD_PEDAL || f->kind == ARC_FIELD_BRAKE) {
					unsigned const id = f->kind == ARC_FIELD_PEDAL ? RETRO_DEVICE_ID_JOYPAD_R2 : RETRO_DEVICE_ID_JOYPAD_L2;
					v = (float) state(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON, id) / 32767.0f;
					if (v < 0.05f && state(port, RETRO_DEVICE_JOYPAD, 0, id)) v = 1;
					v = v * 2 - 1;
					low = p->sys11 ? 0x7F : 0xC0, high = p->sys11 ? 0 : 0xF0;
					if (p->sys12) low = 0, high = 0x15A;
				} else {
					bool const y = f->kind == ARC_FIELD_STICK_Y;
					v = axis(state, port, RETRO_DEVICE_INDEX_ANALOG_LEFT, y ? RETRO_DEVICE_ID_ANALOG_Y : RETRO_DEVICE_ID_ANALOG_X,
						y ? RETRO_DEVICE_ID_JOYPAD_UP : RETRO_DEVICE_ID_JOYPAD_LEFT, y ? RETRO_DEVICE_ID_JOYPAD_DOWN : RETRO_DEVICE_ID_JOYPAD_RIGHT);
					if (y) v = -v;
					low = f->kind == ARC_FIELD_PADDLE ? 0x48 : 0x20;
					high = f->kind == ARC_FIELD_PADDLE ? 0xB7 : 0xDF;
					if (p->sys11) low = 0xC8, high = 0x38;
					if (p->sys12) low = 0xE0, high = 0x320;
				}
				boardAnalog(p, tag[strlen(tag) - 1] - '0', (uint16_t) ((float) low + (v + 1) * 0.5f * (float) (high - low) + 0.5f));
			}
		}
	}
}

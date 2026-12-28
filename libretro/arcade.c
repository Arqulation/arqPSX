/* Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "arcade.h"

#include "arcade/board.h"
#include "arcade/namcos10.h"
#include "arcade/namcos11.h"
#include "arcade/gv.h"
#include "arcade/sets.h"
#include "arcade/sys573.h"
#include "arcade/twinkle.h"
#include "arcade/zn.h"
#include "psx.h"
#include "stickdpad.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static char settingsPath[4096], flashPath[4096];
static bool settingsFailed, flashFailed;
static uint8_t knobs[2];
static bool knobWas[2][2];
static float rolled[4][2];  // what's left of a step of the trackballs
static float turned[2];     // the part of a step that a turntable has gone
static float aim[3][2];  // where each gun points, 0 to 1 across and down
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
	for (int i = 0; i < 6; i++) aim[i / 2][i & 1] = 0.5f;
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
	if (p->zn && znBlank(p)) {
		snprintf(text, size, "First start: the game copies itself from its card, which takes a minute or two. The next starts are quick");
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

// Which stick one of System 10's cabinet sticks is on: each player has two, with an input for each way they go
static unsigned rightStick(const char* tag) {
	return !strncmp(tag, "EXIO_ANALOG", 11) && ((tag[11] - '1') & 2) ? RETRO_DEVICE_INDEX_ANALOG_RIGHT : RETRO_DEVICE_INDEX_ANALOG_LEFT;
}

static bool isAnalog(int kind) {
	return kind == ARC_FIELD_PADDLE || kind == ARC_FIELD_PEDAL || kind == ARC_FIELD_BRAKE || kind == ARC_FIELD_TRIGGER || kind == ARC_FIELD_STICK_X || kind == ARC_FIELD_STICK_Y;
}

// A mahjong panel on a keyboard, where MAME has it
static const struct { unsigned key; const char* name; } panelKeys[ARC_KEYS] = {
	{ RETROK_a, "A" }, { RETROK_b, "B" }, { RETROK_c, "C" }, { RETROK_d, "D" }, { RETROK_e, "E" }, { RETROK_f, "F" }, { RETROK_g, "G" }, { RETROK_h, "H" },
	{ RETROK_i, "I" }, { RETROK_j, "J" }, { RETROK_k, "K" }, { RETROK_l, "L" }, { RETROK_m, "M" }, { RETROK_n, "N" }, { RETROK_LCTRL, "Kan" },
	{ RETROK_LALT, "Pon" }, { RETROK_SPACE, "Chi" }, { RETROK_LSHIFT, "Reach" }, { RETROK_z, "Ron" },
};
// And on a pad, as in arqCADE: left and right go along the keys, one button presses the one that is shown, and the calls have their own
static const struct { unsigned id; enum ArcKey key; } calls[] = {
	{ RETRO_DEVICE_ID_JOYPAD_A, ARC_KEY_RON }, { RETRO_DEVICE_ID_JOYPAD_Y, ARC_KEY_CHI }, { RETRO_DEVICE_ID_JOYPAD_X, ARC_KEY_PON },
	{ RETRO_DEVICE_ID_JOYPAD_L, ARC_KEY_KAN }, { RETRO_DEVICE_ID_JOYPAD_R, ARC_KEY_REACH },
};

static bool hasPanel(void) {
	const struct ArcInputList* in = &arcInputs[arcGame.set->inputs];
	for (int i = in->first; i < in->first + in->count; i++) if (!strcmp(arcStrings[arcPorts[i].tag], "KEY0")) return true;
	return false;
}

static void showPanel(retro_environment_t environment, int at) {
	char text[96] = "";
	for (int k = 0; k < ARC_KEYS; k++) snprintf(text + strlen(text), sizeof text - strlen(text), k == at ? "[%s] " : "%s ", panelKeys[k].name);
	struct retro_message_ext message = { .msg = text, .duration = 2500, .priority = 1, .level = RETRO_LOG_INFO, .target = RETRO_MESSAGE_TARGET_OSD, .type = RETRO_MESSAGE_TYPE_STATUS, .progress = -1 };
	environment(RETRO_ENVIRONMENT_SET_MESSAGE_EXT, &message);
}

static void readPanel(struct ZnPanel* k, retro_environment_t environment, retro_input_state_t state, bool dpad) {
	enum { FIRST = 18, EACH = 5 };  // the frames until a held direction repeats, and between its steps
	unsigned const stick = dpad ? stickDpadHeld(state, 0) : 0;
	bool const left = state(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT) || stick >> RETRO_DEVICE_ID_JOYPAD_LEFT & 1;
	bool const right = state(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT) || stick >> RETRO_DEVICE_ID_JOYPAD_RIGHT & 1;
	k->moves = left == right ? 0 : k->moves < FIRST + EACH ? k->moves + 1 : FIRST + 1;
	k->key %= ARC_KEYS;
	if (k->moves == 1 || k->moves == FIRST + EACH) {
		k->key = (uint8_t) ((k->key + (left ? ARC_KEYS - 1 : 1)) % ARC_KEYS);
		showPanel(environment, k->key);
	}
	k->keys = state(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_B) ? 1u << k->key : 0;
	for (size_t i = 0; i < sizeof calls / sizeof *calls; i++) if (state(0, RETRO_DEVICE_JOYPAD, 0, calls[i].id)) k->keys |= 1u << calls[i].key;
	for (int i = 0; i < ARC_KEYS; i++) if (state(0, RETRO_DEVICE_KEYBOARD, 0, panelKeys[i].key)) k->keys |= 1u << i;
}

static bool stickUsed[4];  // a wheel, a rod or a gun is on the left stick

void arcadeControls(retro_environment_t environment, bool dpad) {
	static struct retro_input_descriptor list[192];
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
			if (arcGame.set->board == ARC_BOARD_KONAMIGV && (f->kind == ARC_FIELD_TRIGGER || f->kind == ARC_FIELD_POSITION)) continue;  // (its sensors: below)
			if (arcGame.set->board == ARC_BOARD_TWINKLE && f->kind == ARC_FIELD_STICK_Y) continue;  // (its volumes: always all the way up)
			switch (f->kind) {
			case ARC_FIELD_TRACKBALL_X: device = RETRO_DEVICE_ANALOG; id = RETRO_DEVICE_ID_ANALOG_X; name = "Trackball X"; break;
			case ARC_FIELD_TRACKBALL_Y: device = RETRO_DEVICE_ANALOG; id = RETRO_DEVICE_ID_ANALOG_Y; name = "Trackball Y"; break;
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
			case ARC_FIELD_BUTTON:
				if (f->number >= 1 && f->number <= 10) id = buttonIds[f->number - 1];
				if (!strcmp(arcStrings[arcPorts[i].tag], "PADS") && f->number >= 1 && f->number <= 6) id = buttonIds[sys573Columns[f->number - 1] - 1];
				if (arcGame.set->board == ARC_BOARD_KONAMIGQ && f->number < 3) name = f->number == 1 ? "Trigger" : "Reload";
				break;
			case ARC_FIELD_PADDLE: device = RETRO_DEVICE_ANALOG; id = RETRO_DEVICE_ID_ANALOG_X; name = "Wheel"; break;
			case ARC_FIELD_PEDAL: device = RETRO_DEVICE_ANALOG; index = RETRO_DEVICE_INDEX_ANALOG_BUTTON; id = RETRO_DEVICE_ID_JOYPAD_R2; name = "Pedal"; break;
			case ARC_FIELD_TRIGGER: device = RETRO_DEVICE_ANALOG; index = RETRO_DEVICE_INDEX_ANALOG_BUTTON; id = RETRO_DEVICE_ID_JOYPAD_R2; name = "Accelerator"; break;
			case ARC_FIELD_BRAKE: device = RETRO_DEVICE_ANALOG; index = RETRO_DEVICE_INDEX_ANALOG_BUTTON; id = RETRO_DEVICE_ID_JOYPAD_L2; name = "Brake Pedal"; break;
			case ARC_FIELD_STICK_X: device = RETRO_DEVICE_ANALOG; id = RETRO_DEVICE_ID_ANALOG_X; name = "Rod X"; index = rightStick(arcStrings[arcPorts[i].tag]); break;
			case ARC_FIELD_STICK_Y: device = RETRO_DEVICE_ANALOG; id = RETRO_DEVICE_ID_ANALOG_Y; name = arcGame.set->board == ARC_BOARD_NAMCOS12 ? "Speed Lever" : "Rod Y"; index = rightStick(arcStrings[arcPorts[i].tag]); break;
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
			if (f->name && f->kind != ARC_FIELD_TRIGGER) name = arcStrings[f->name] + (strncmp(arcStrings[f->name], "%p ", 3) ? 0 : 3);  // (MAME puts the player's number there)
			if (name) snprintf(names[n], sizeof names[n], "%s", name);
			else snprintf(names[n], sizeof names[n], "Button %d", f->number);
			list[n] = (struct retro_input_descriptor) { f->player, device, index, id, names[n] };
			n++;
			if (f->kind == ARC_FIELD_TRIGGER) list[n++] = (struct retro_input_descriptor) { f->player, device, index, RETRO_DEVICE_ID_JOYPAD_L2, "Brake" };
			if (f->kind == ARC_FIELD_TRACKBALL_X && arcGame.set->board == ARC_BOARD_TWINKLE) {  // (a turntable: the D-pad turns it too)
				list[n++] = (struct retro_input_descriptor) { f->player, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_LEFT, "Turntable Left" };
				list[n++] = (struct retro_input_descriptor) { f->player, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_RIGHT, "Turntable Right" };
			}
		}
	}
	if (!strncmp(arcGame.set->name, "mrtlbeat", 8)) {  // (its sensors, which MAME has no inputs for)
		static const char* const zones[8] = { "Top Left", "Middle Left", "Bottom Left", "Top Right", "Middle Right", "Bottom Right", "Left Side", "Right Side" };
		for (int z = 0; z < 8; z++) {
			unsigned const id = z < 6 ? buttonIds[sys573Columns[z] - 1] : z == 6 ? RETRO_DEVICE_ID_JOYPAD_LEFT : RETRO_DEVICE_ID_JOYPAD_RIGHT;
			int at = 0;
			while (at < n && (list[at].port || list[at].device != RETRO_DEVICE_JOYPAD || list[at].id != id)) at++;
			list[at] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_JOYPAD, 0, id, zones[z] };
			if (at == n) n++;
		}
	}
	if (!strncmp(arcGame.set->machine, "ns10_ippo", 9)) {  // (MAME has the punch pad's sensors as buttons)
		static const char* const more[] = { "Hard Punch", "Medium Punch", "Light Punch", "Select", "Select" };
		unsigned const ids[] = { buttonIds[0], buttonIds[1], buttonIds[2], RETRO_DEVICE_ID_JOYPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_RIGHT };
		int out = 0;
		for (int i = 0; i < n; i++) if (!strstr(list[i].description, "Sensor")) list[out++] = list[i];
		n = out;
		for (int i = 0; i < 5; i++) list[n++] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_JOYPAD, 0, ids[i], more[i] };
	}
	if (!strcmp(arcGame.set->machine, "ns10_nflclsfb")) {  // (MAME has none of its trackballs, and its buttons for all in one place)
		static const struct { unsigned id; const char* name; } keys[] = {
			{ RETRO_DEVICE_ID_JOYPAD_START, "Start" }, { RETRO_DEVICE_ID_JOYPAD_B, "Pass 1" }, { RETRO_DEVICE_ID_JOYPAD_A, "Pass 2" },
			{ RETRO_DEVICE_ID_JOYPAD_L, "Choose Left" }, { RETRO_DEVICE_ID_JOYPAD_R, "Choose Right" }, { RETRO_DEVICE_ID_JOYPAD_Y, "Decide" },
			{ RETRO_DEVICE_ID_JOYPAD_LEFT, "Roll Left" }, { RETRO_DEVICE_ID_JOYPAD_RIGHT, "Roll Right" }, { RETRO_DEVICE_ID_JOYPAD_UP, "Roll Up" }, { RETRO_DEVICE_ID_JOYPAD_DOWN, "Roll Down" },
		};
		int out = 0;
		for (int i = 0; i < n; i++) if (list[i].device == RETRO_DEVICE_JOYPAD && list[i].id == RETRO_DEVICE_ID_JOYPAD_SELECT) list[out++] = list[i];
		n = out;
		for (unsigned port = 0; port < 4; port++) {
			for (size_t i = 0; i < sizeof keys / sizeof *keys; i++) list[n++] = (struct retro_input_descriptor) { port, RETRO_DEVICE_JOYPAD, 0, keys[i].id, keys[i].name };
			for (unsigned y = 0; y < 2; y++) list[n++] = (struct retro_input_descriptor) { port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, y ? RETRO_DEVICE_ID_ANALOG_Y : RETRO_DEVICE_ID_ANALOG_X, y ? "Trackball Y" : "Trackball X" };
			stickUsed[port] = true;
		}
		list[n++] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_X, "Test Menu Enter" };
		clicks[0] = false;  // (none of these is on L3)
	}
	if (!strcmp(arcGame.set->name, "fambowl")) {  // (the ball, which MAME has no inputs for)
		const struct retro_input_descriptor ball[4] = {
			{ 0, RETRO_DEVICE_JOYPAD, 0, buttonIds[1], "Roll the Ball" },
			{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X, "Ball Aim" },
			{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y, "Ball Speed" },
			{ 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X, "Ball Curve" },
		};
		for (int k = 0; k < 4; k++) {
			int at = 0;
			while (at < n && (list[at].port || list[at].device != ball[k].device || list[at].index != ball[k].index || list[at].id != ball[k].id)) at++;
			list[at] = ball[k];
			if (at == n) n++;
		}
		stickUsed[0] = true;
	}
	if (!strncmp(arcGame.set->machine, "ns10_taiko", 10)) {  // (MAME puts the right rim and the test menu's Enter on one button)
		for (int i = 0; i < n; i++) if (!list[i].port && list[i].device == RETRO_DEVICE_JOYPAD && list[i].id == buttonIds[0]) list[i].description = "P1R Rim / Enter";
	}
	if (!strcmp(arcGame.set->machine, "kdeadeye")) for (unsigned port = 0; port < 2; port++) list[n++] = (struct retro_input_descriptor) { port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A, "Reload" };
	if (!strcmp(arcGame.set->machine, "tmosh")) {
		list[n++] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2, "Pulse Slower" };
		list[n++] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2, "Pulse Faster" };
		list[n++] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y, "Sweat" };
	}
	if (hasPanel()) {
		static const char* const more[] = { "Panel Left", "Panel Right", "Press Key" };
		static const unsigned ids[] = { RETRO_DEVICE_ID_JOYPAD_LEFT, RETRO_DEVICE_ID_JOYPAD_RIGHT, RETRO_DEVICE_ID_JOYPAD_B };
		int out = 0;  // (the panel's are in the place of a lever's that the cabinet has too)
		for (int i = 0; i < n; i++) if (list[i].port || list[i].device != RETRO_DEVICE_JOYPAD || list[i].id == RETRO_DEVICE_ID_JOYPAD_START || list[i].id == RETRO_DEVICE_ID_JOYPAD_SELECT) list[out++] = list[i];
		n = out;
		for (int i = 0; i < 3; i++) list[n++] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_JOYPAD, 0, ids[i], more[i] };
		for (size_t i = 0; i < sizeof calls / sizeof *calls; i++) list[n++] = (struct retro_input_descriptor) { 0, RETRO_DEVICE_JOYPAD, 0, calls[i].id, panelKeys[calls[i].key].name };
		memset(seen[0], 0, sizeof seen[0]);
		seen[0][RETRO_DEVICE_ID_JOYPAD_LEFT][0] = true;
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
	// (a ZN or GV board's games are reloaded by a shot beside the screen)
	bool const reloads = state(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_RELOAD) || (p->gv && state(port, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_A));
	if ((p->gv && reloads) || ((p->zn || p->gv) && (reloads || state(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN)) && x == 0 && y == 0)) boardGun(p, (int) port, -1, -1);
	else boardGun(p, (int) port, aim[port][0], aim[port][1]);
	return reloads || state(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_TRIGGER) != 0;
}

// Trackballs, by the left stick or a mouse
static void readBalls(struct Psx* p, retro_input_state_t state) {
	for (unsigned port = 0; port < (p->gv ? 2 : 4); port++) {
		int steps[2];
		for (int k = 0; k < 2; k++) {
			float v = (float) state(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_LEFT, k ? RETRO_DEVICE_ID_ANALOG_Y : RETRO_DEVICE_ID_ANALOG_X) / 32767.0f;
			if (v > -0.08f && v < 0.08f) v = 0;
			rolled[port][k] += v * 24;
			steps[k] = (int) rolled[port][k];
			rolled[port][k] -= (float) steps[k];
			steps[k] += state(port, RETRO_DEVICE_MOUSE, 0, k ? RETRO_DEVICE_ID_MOUSE_Y : RETRO_DEVICE_ID_MOUSE_X);
		}
		if (p->gv) gvRoll(p, (int) port, steps[0], steps[1]);
		else sys10Roll(p, (int) port, steps[0], steps[1]);
	}
}
// Konami's GV: a player's pulse and sweat
static void readGv(struct Psx* p, retro_input_state_t state) {
	readBalls(p, state);
	// (L2 and R2 take the pulse from 80 beats a minute to 50 or 150)
	bool const slower = state(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_L2), faster = state(0, RETRO_DEVICE_JOYPAD, 0, RETRO_DEVICE_ID_JOYPAD_R2);
	float const sweat = (float) -state(0, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_Y) / 32767.0f;
	gvAnalog(p, 0, slower == faster ? 80 : slower ? 50 : 150);
	gvAnalog(p, 1, sweat < 0.08f ? 0 : sweat >= 1 ? 128 : (uint8_t) (sweat * 128));
}

void arcadeInput(struct Psx* p, retro_environment_t environment, retro_input_state_t state, bool dpad) {
	struct ZnPanel* const panel = znPanel(p);
	if (panel) readPanel(panel, environment, state, dpad);
	unsigned const guns = !boardHasGuns(p) ? 0 : arcGame.set->board == ARC_BOARD_KONAMIGQ ? 3 : 2;
	for (unsigned port = 0; port < 4; port++) {
		uint32_t held = 0;
		for (int i = 0; i < 10; i++) if (state(port, RETRO_DEVICE_JOYPAD, 0, buttonIds[i])) held |= buttonBits[i];
		for (size_t i = 0; i < sizeof others / sizeof *others; i++) if (state(port, RETRO_DEVICE_JOYPAD, 0, others[i].id)) held |= others[i].bit;
		if (panel && !port) held &= SYS573_START | SYS573_COIN | SYS573_BUTTON9 | SYS573_BUTTON10;  // (the others are the panel's)
		if (dpad && !(panel && !port) && !stickUsed[port] && !(port < guns)) {
			unsigned const ways = stickDpadHeld(state, port);
			for (int i = 0; i < 4; i++) if (ways >> others[i].id & 1) held |= others[i].bit;
		}
		if (!port) {
			if (!clicks[0] && (held & SYS573_BUTTON9)) held |= SYS573_SERVICE;
			if (!clicks[1] && (held & SYS573_BUTTON10)) held |= SYS573_TEST;
		}
		if (port < guns) {
			bool const fires = gun(p, state, port);
			// (Konami's GQ is reloaded by a switch on the gun, which a shot beside the screen presses here too)
			if (p->gq && (state(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_RELOAD) || (fires && state(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_IS_OFFSCREEN)))) held |= SYS573_BUTTON2;
			else if (fires) held |= SYS573_BUTTON1;
			if (state(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_AUX_A)) held |= SYS573_BUTTON2;
			if (state(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_START)) held |= SYS573_START;
			if (state(port, RETRO_DEVICE_LIGHTGUN, 0, RETRO_DEVICE_ID_LIGHTGUN_SELECT)) held |= SYS573_COIN;
		}
		boardInput(p, (int) port, held);
	}
	if (p->gv) readGv(p, state);
	if (p->sys10 && sys10HasBalls(p)) readBalls(p, state);
	if (p->sys11 && sys11HasLane(p)) {  // (the bowling game: the left stick aims and sets the speed, the right one curves)
		float v[3];
		static const unsigned sticks[3][2] = { { RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_X }, { RETRO_DEVICE_INDEX_ANALOG_LEFT, RETRO_DEVICE_ID_ANALOG_Y }, { RETRO_DEVICE_INDEX_ANALOG_RIGHT, RETRO_DEVICE_ID_ANALOG_X } };
		for (int k = 0; k < 3; k++) {
			v[k] = (float) state(0, RETRO_DEVICE_ANALOG, sticks[k][0], sticks[k][1]) / 32767.0f;
			if (v[k] > -0.08f && v[k] < 0.08f) v[k] = 0;
		}
		sys11Bowl(p, v[0], -v[1], v[2]);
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
			} else if (p->sys10 && !strncmp(tag, "EXIO_ANALOG", 11) && (f->kind == ARC_FIELD_STICK_X || f->kind == ARC_FIELD_STICK_Y)) {
				int const n = tag[11] - '0';
				float v = (float) state(port, RETRO_DEVICE_ANALOG, rightStick(tag), f->kind == ARC_FIELD_STICK_Y ? RETRO_DEVICE_ID_ANALOG_Y : RETRO_DEVICE_ID_ANALOG_X) / 32767.0f;
				if (v > -0.08f && v < 0.08f) v = 0;
				if ((n & 3) == 2 || (n & 3) == 3) v = -v;  // (the right sticks are in the cabinet the other way around)
				boardAnalog(p, n, (uint16_t) ((v < -1 ? 0 : v + 1) * 511.5f));
			} else if (isAnalog(f->kind) && (!strncasecmp(tag, "analog", 6) || !strncmp(tag, "ADC", 3) || !strncmp(tag, "HANDLE", 6) || !strncmp(tag, "JVS_ANALOG", 10))) {
				float v;
				int low, high;
				bool const truck = p->sys12 && !strcmp(arcGame.set->machine, "truckk");
				// (what the cabinets' own turn between, by MAME's notes)
				if (f->kind == ARC_FIELD_TRIGGER) {
					v = 0;
					for (int way = 0; way < 2; way++) {
						unsigned const id = way ? RETRO_DEVICE_ID_JOYPAD_R2 : RETRO_DEVICE_ID_JOYPAD_L2;
						float by = (float) state(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON, id) / 32767.0f;
						if (by < 0.05f && state(port, RETRO_DEVICE_JOYPAD, 0, id)) by = 1;
						v += way ? by : -by;
					}
					low = 0xFF, high = 0;
				} else if (f->kind == ARC_FIELD_PEDAL || f->kind == ARC_FIELD_BRAKE) {
					unsigned const id = f->kind == ARC_FIELD_PEDAL ? RETRO_DEVICE_ID_JOYPAD_R2 : RETRO_DEVICE_ID_JOYPAD_L2;
					v = (float) state(port, RETRO_DEVICE_ANALOG, RETRO_DEVICE_INDEX_ANALOG_BUTTON, id) / 32767.0f;
					if (v < 0.05f && state(port, RETRO_DEVICE_JOYPAD, 0, id)) v = 1;
					v = v * 2 - 1;
					low = p->sys11 ? 0x7F : 0xC0, high = p->sys11 ? 0 : 0xF0;
					if (p->sys12) low = 0, high = 0x15A;
					if (truck) low = 0x3FF, high = 0;
					if (*tag == 'J') low = f->kind == ARC_FIELD_PEDAL ? 0x3B6 : 0x1F8, high = f->kind == ARC_FIELD_PEDAL ? 0x11A : 0xF8;
				} else {
					bool const y = f->kind == ARC_FIELD_STICK_Y;
					v = axis(state, port, RETRO_DEVICE_INDEX_ANALOG_LEFT, y ? RETRO_DEVICE_ID_ANALOG_Y : RETRO_DEVICE_ID_ANALOG_X,
						y ? RETRO_DEVICE_ID_JOYPAD_UP : RETRO_DEVICE_ID_JOYPAD_LEFT, y ? RETRO_DEVICE_ID_JOYPAD_DOWN : RETRO_DEVICE_ID_JOYPAD_RIGHT);
					if (y) v = -v;
					low = f->kind == ARC_FIELD_PADDLE ? 0x48 : 0x20;
					high = f->kind == ARC_FIELD_PADDLE ? 0xB7 : 0xDF;
					if (p->sys11) low = 0xC8, high = 0x38;
					if (p->sys12) low = 0xE0, high = 0x320;
					if (truck) low = 0, high = 0x3FF;
					if (*tag == 'J') low = 0x298, high = 0x58;
					if (p->sys12 && y) low = 0x95, high = 0x397;  // (a train's lever, whose middle isn't half way)
					if (p->zn) low = 1, high = 0xFF;
				}
				boardAnalog(p, tag[strlen(tag) - 1] - '0' + (*tag == 'H' ? 2 : 0), (uint16_t) ((float) low + (v + 1) * 0.5f * (float) (high - low) + 0.5f));
			}
		}
	}
}

#!/usr/bin/env python3
# Copyright (c) 2026 Magnominus
#
# SPDX-License-Identifier: GPL-2.0-or-later

"""Makes src/arcade/sets.inc, the arcade sets arqPSX knows, from the lists in a MAME source tree.

    tools/mksets.py MAME_SOURCE > src/arcade/sets.inc

From each driver below it takes facts: what a set is called, which files it has, their sizes and
checksums and where they go, and what the cabinet's ports are wired to. A new board is a line in DRIVERS
and, if it brings any, new load macros in LOADS. Whatever the tool doesn't know stops it, so that nothing
is dropped quietly.
"""

import re
import sys
import zlib

MAME = "0.289"

# The boards: arqPSX's name for each (enum ArcBoardId) and the MAME files that list its sets.
DRIVERS = [("SYS573", ["src/mame/konami/ksys573.cpp"]), ("NAMCOS11", ["src/mame/namco/namcos11.cpp"]),
           ("NAMCOS12", ["src/mame/namco/namcos12.cpp"]), ("ZN", ["src/mame/sony/zn.cpp"]),
           ("TWINKLE", ["src/mame/konami/twinkle.cpp"]), ("ZN", ["src/mame/sony/taitogn.cpp"]),
           ("KONAMIGV", ["src/mame/konami/konamigv.cpp"]), ("NAMCOS10", ["src/mame/namco/namcos10.cpp"]),
           ("KONAMIGQ", ["src/mame/konami/konamigq.cpp"])]

# Lists of inputs that several drivers share.
SHARED_INPUTS = ["src/mame/shared/mahjong.cpp"]

# A mahjong panel's keys, in enum ArcKey's order.
MAHJONG = list("ABCDEFGHIJKLMN") + ["KAN", "PON", "CHI", "REACH", "RON"]

# How each load macro spreads a file: bytes at a time, reversed or not, bytes passed over after each group.
LOADS = {
	"ROM_LOAD": (1, False, 0), "ROM_LOAD16_BYTE": (1, False, 1), "ROM_LOAD16_WORD": (2, False, 0),
	"ROM_LOAD16_WORD_SWAP": (2, True, 0), "ROM_LOAD32_BYTE": (1, False, 3), "ROM_LOAD64_BYTE": (1, False, 7),
	"ROM_LOAD64_WORD": (2, False, 6), "ROM_LOAD32_WORD": (2, False, 2),
}

# Memories that hold logic chips' equations or a protection chip's unread program: listed, not needed.
OPTIONAL = re.compile(r"plds?$|^pal$|^protection_pic$")

KINDS = {
	"SERVICE": "TEST", "JOYSTICK_UP": "UP", "JOYSTICK_DOWN": "DOWN", "JOYSTICK_LEFT": "LEFT", "JOYSTICK_RIGHT": "RIGHT",
	"UNKNOWN": "FIXED", "UNUSED": "FIXED", "TILT": "FIXED", "PEDAL2": "BRAKE", "OUTPUT": "FIXED", "CUSTOM": "DEVICE", "DIAL": "DIAL",
	"POSITIONAL": "POSITION", "SELECT": "SELECT", "VOLUME_DOWN": "FIXED", "VOLUME_UP": "FIXED",
	"JOYSTICKLEFT_UP": "UP", "JOYSTICKLEFT_DOWN": "DOWN", "JOYSTICKLEFT_LEFT": "LEFT", "JOYSTICKLEFT_RIGHT": "RIGHT",
	"JOYSTICKRIGHT_UP": "UP2", "JOYSTICKRIGHT_DOWN": "DOWN2", "JOYSTICKRIGHT_LEFT": "LEFT2", "JOYSTICKRIGHT_RIGHT": "RIGHT2",
	"AD_STICK_X": "STICK_X", "AD_STICK_Y": "STICK_Y", "LIGHTGUN_X": "GUN_X", "LIGHTGUN_Y": "GUN_Y", "MOUSE_X": "MOUSE_X",
	"MOUSE_Y": "MOUSE_Y", "PADDLE": "PADDLE", "PADDLE_V": "TRIGGER", "PEDAL": "PEDAL", "TRACKBALL_X": "TRACKBALL_X", "TRACKBALL_Y": "TRACKBALL_Y",
}
ROTATIONS = {"ROT0": 0, "ROT90": 3, "ROT180": 2, "ROT270": 1}

# A port that only chooses which switches MAME shows: nothing on the board reads it.
NOT_WIRED = "HW_TYPE"


def crc(text):
	return zlib.crc32(text.lower().encode())


def without_comments(text):
	keep = re.compile(r'("(?:\\.|[^"\\])*")|/\*.*?\*/|//[^\n]*', re.S)
	return keep.sub(lambda m: m.group(1) or "\n" * m.group(0).count("\n"), text)


def arguments(text, start):
	"""The arguments of the call whose opening parenthesis is just before start, and where it ends."""
	out, depth, quoted, begin, i = [], 0, False, start, start
	while True:
		c = text[i]
		if c == '"' and text[i - 1] != "\\":
			quoted = not quoted
		elif quoted:
			pass
		elif c in "([":
			depth += 1
		elif c in ")]" and depth:
			depth -= 1
		elif c == ")":
			last = text[begin:i].strip()
			return out + ([last] if last or out else []), i + 1
		elif c == "," and not depth:
			out.append(text[begin:i].strip())
			begin = i + 1
		i += 1


def macros_of(text):
	"""The file's own macros with arguments, and the text without its preprocessor lines."""
	found = {}
	for m in re.finditer(r"^[ \t]*#[ \t]*define[ \t]+(\w+)\(([^)]*)\)((?:[^\n]*\\\n)*[^\n]*)", text, re.M):
		found[m.group(1)] = ([p.strip() for p in m.group(2).split(",")], m.group(3).replace("\\\n", "\n"))
	return found


def calls(text, macros):
	"""The macro calls in a block in order, the file's own ones replaced by what they stand for."""
	at = 0
	for m in iter(lambda: re.compile(r"\b([A-Z][A-Z0-9_]*)\s*\(").search(text, at), None):
		args, at = arguments(text, m.end())
		if m.group(1) in macros:
			names, body = macros[m.group(1)]
			for name, value in zip(names, args):
				body = re.sub(r"\b%s\b" % name, lambda _: value, body)
			yield from calls(body, macros)
		else:
			yield m.group(1), args


def number(text, constants):
	text = re.sub(r"\b[A-Z_]\w*\b", lambda m: str(constants.get(m.group(0), m.group(0))), text)
	if not re.fullmatch(r"[0-9a-fA-Fx+*/() <\-]+", text):
		sys.exit("mksets: not a number: " + text)
	return int(eval(text.replace("/", "//")))


def text_of(argument):
	"""A string argument: literals side by side, or a DEF_STR."""
	m = re.fullmatch(r"DEF_STR\(\s*(\w+)\s*\)", argument)
	if m:
		word = m.group(1)
		coins = re.fullmatch(r"(\d+)C_(\d+)C", word)
		if coins:
			a, b = coins.groups()
			return "%s Coin%s / %s Credit%s" % (a, "s" * (a != "1"), b, "s" * (b != "1"))
		return word.replace("_", " ")
	return "".join(re.findall(r'"((?:\\.|[^"\\])*)"', argument))


class Pool:
	"""Lists that sets share: the same list is stored once."""
	def __init__(self):
		self.items, self.known = [], {}

	def add(self, rows):
		key = tuple(rows)
		if key not in self.known:
			self.known[key] = len(self.items)
			self.items += rows
		return self.known[key]


class Strings:
	def __init__(self, *first):
		self.items = list(first)

	def add(self, text):
		if text not in self.items:
			self.items.append(text)
		return self.items.index(text)


tags, strings = Strings(), Strings("")
roms, settings, fields, ports = Pool(), Pool(), Pool(), Pool()


def hash_of(argument):
	m = re.search(r"CRC\(\s*([0-9a-fA-F]+)\s*\)", argument)
	flags = [f for f, word in (("NODUMP", "NO_DUMP"), ("BADDUMP", "BAD_DUMP")) if word in argument]
	return int(m.group(1), 16) if m else 0, ["ARC_ROM_" + f for f in flags]


def memories(body, macros, constants, bioses, default):
	"""A set's memories: (tag, size, fill, optional, its rows in arcRoms); its system BIOS choices go in bioses
	and the one it starts with in default[0]."""
	out, rows, last = [], None, None

	def value(text):
		return number(text, constants)

	for name, args in calls(body, macros):
		if name in ("ROM_REGION", "ROM_REGION16_BE", "ROM_REGION16_LE", "ROM_REGION32_BE", "ROM_REGION32_LE"):
			tag, rows = text_of(args[1]), []
			out.append([tag, value(args[0]), 255 if "ERASEFF" in args[2] else 0, bool(OPTIONAL.search(tag)), rows])
		elif name == "DISK_REGION":
			rows = []
			out.append([text_of(args[0]), 0, 0, False, rows])
		elif name in ("DISK_IMAGE_READONLY", "DISK_IMAGE"):
			m = re.search(r"SHA1\((\w{8})", args[2])
			rows.append([int(m.group(1), 16) if m else 0, strings.add(text_of(args[0])), 0, 0, 0, "DISC", 1, 0,
				"0" if m else "ARC_ROM_NODUMP", 0])
		elif name in LOADS or name == "ROMX_LOAD":
			group, swap, skip = LOADS.get(name, (1, False, 0))
			check, flags = hash_of(args[3])
			choice = 0
			if name == "ROMX_LOAD":
				m = re.fullmatch(r"ROM_BIOS\(\s*(\d+)\s*\)", args[4].strip())
				if not m:
					sys.exit("mksets: ROMX_LOAD flags it doesn't know: " + args[4])
				choice = int(m.group(1)) + 1
			last = [check, crc(text_of(args[0])), value(args[1]), value(args[2]), value(args[2]), "LOAD", group, skip,
				"|".join((["ARC_ROM_SWAP"] if swap else []) + flags) or "0", choice]
			rows.append(last)
		elif name == "ROM_SYSTEM_BIOS":
			bioses.append((int(args[0]), text_of(args[1])))
		elif name == "ROM_DEFAULT_BIOS":
			default[0] = text_of(args[0])
		elif name in ("ROM_CONTINUE", "ROM_RELOAD", "ROM_IGNORE"):
			at, length = (0, value(args[0])) if name == "ROM_IGNORE" else (value(args[0]), value(args[1]))
			rows.append([0, 0, at, length, 0, name[4:]] + last[6:])
			if name != "ROM_RELOAD":
				last[4] += length  # the file is as long as what is read or passed over in all
		elif name == "ROM_FILL":
			rows.append([value(args[2]), 0, value(args[0]), value(args[1]), 0, "FILL", 1, 0, "0", 0])
		elif name == "ROM_COPY":
			rows.append([value(args[1]), crc(text_of(args[0])), value(args[2]), value(args[3]), 0, "COPY", 1, 0, "0", 0])
		elif name not in ("CRC", "SHA1", "BAD_DUMP", "NO_DUMP", "ROM_BIOS"):
			sys.exit("mksets: a ROM macro it doesn't know: " + name)
	return out


def ports_of(name, blocks, macros, constants):
	"""A cabinet's ports by tag, each a list of fields, following the lists it builds on."""
	have, port, dip = {}, None, None
	level = {"IP_ACTIVE_LOW": True, "IP_ACTIVE_HIGH": False}

	def put(mask, rest, kind, number_=0, label=""):
		nonlocal dip
		# A field takes the place of what an earlier list had on its bits
		have[port] = [f for f in have[port] if not f["mask"] & mask or f.get("when")]
		have[port].append(dict(mask=mask, value=rest & mask, kind=kind, player=0, number=number_, name=label, settings=[]))
		dip = have[port][-1]

	def rest_of(mask, text):
		return (mask if level[text] else 0) if text in level else number(text, constants)

	target = None  # what a PORT_CONDITION applies to: a field or one of its settings
	for macro, args in calls(blocks[name], macros):
		if macro == "PORT_INCLUDE":
			have.update(ports_of(args[0], blocks, macros, constants))
		elif macro in ("PORT_START", "PORT_MODIFY"):
			port = text_of(args[0])
			if macro == "PORT_START":
				have[port] = []
		elif macro == "PORT_BIT":
			mask, word = number(args[0], constants), args[2].replace("IPT_", "")
			if word == "START":  # (whose it is comes in a PORT_PLAYER)
				word = "START1"
			m = re.fullmatch(r"(BUTTON|START|COIN|SERVICE)(\d+)", word)
			key = word[8:] if word.startswith("MAHJONG_") else None
			if key in MAHJONG:
				put(mask, rest_of(mask, args[1]), "KEY", MAHJONG.index(key))
				target = dip
				continue
			if not m and word not in KINDS:
				sys.exit("mksets: a kind of input it doesn't know: " + word)
			put(mask, rest_of(mask, args[1]), m.group(1) if m else KINDS[word], int(m.group(2)) if m else 0)
			target = dip
			if m and m.group(1) in ("START", "COIN"):
				dip["player"] = int(m.group(2)) - 1
		elif macro == "PORT_PLAYER":
			dip["player"] = int(args[0]) - 1
		elif macro == "PORT_NAME":
			dip["name"] = re.sub(r"^P\d ", "", text_of(args[0]))
		elif macro == "PORT_POSITIONS":
			dip["number"] = int(args[0])
		elif macro in ("PORT_DIPNAME", "PORT_CONFNAME"):
			mask = number(args[0], constants)
			put(mask, number(args[1], constants), "DIP", 0, text_of(args[2]))
			target = dip
		elif macro in ("PORT_DIPSETTING", "PORT_CONFSETTING"):
			target = dict(value=number(args[0], constants), name=text_of(args[1]))
			dip["settings"].append(target)
		elif macro in ("PORT_DIPUNUSED", "PORT_DIPUNKNOWN", "PORT_DIPUNUSED_DIPLOC", "PORT_DIPUNKNOWN_DIPLOC"):
			mask = number(args[0], constants)
			put(mask, rest_of(mask, args[1]) if args[1] in level else number(args[1], constants), "FIXED")
			target = dip
		elif macro in ("PORT_SERVICE", "PORT_SERVICE_NO_TOGGLE", "PORT_SERVICE_DIPLOC"):
			mask = number(args[0], constants)
			put(mask, rest_of(mask, args[1]), "TEST")
			target = dip
		elif macro == "PORT_CONDITION":
			target["when"] = (text_of(args[0]), number(args[1], constants), args[2], number(args[3], constants))
		elif macro not in ("PORT_8WAY", "PORT_4WAY", "PORT_DIPLOCATION", "PORT_SENSITIVITY", "PORT_KEYDELTA", "PORT_CENTERDELTA",
				"PORT_CHANGED_MEMBER", "PORT_IMPULSE", "PORT_CODE_DEC", "PORT_CODE_INC", "PORT_WRITE_LINE_DEVICE_MEMBER", "PORT_READ_LINE_DEVICE_MEMBER", "PORT_REMAP_TABLE",
				"PORT_WRAPS", "PORT_REVERSE", "DEF_STR", "FUNC", "PORT_16WAY", "PORT_WRITE_LINE_MEMBER", "PORT_READ_LINE_MEMBER",
				"PORT_CUSTOM_MEMBER", "PORT_CROSSHAIR", "PORT_MINMAX", "PORT_CODE"):
			sys.exit("mksets: a port macro it doesn't know: " + macro)
	return have


def as_delivered(have):
	"""Fields and settings that hang on another switch, kept as they are with the switches as delivered."""
	def holds(when):
		tag, mask, how, value = when
		rest = sum(f["value"] for f in have.get(tag, []) if not f.get("when")) & mask
		return {"EQUALS": rest == value, "NOTEQUALS": rest != value}[how]

	for tag in have:
		have[tag] = [f for f in have[tag] if not f.get("when") or holds(f["when"])]
		for f in have[tag]:
			f["settings"] = [s for s in f["settings"] if not s.get("when") or holds(s["when"])]
	return have


def cabinet(name, blocks, macros, constants):
	"""A cabinet's rows in arcPorts."""
	rows = []
	for tag, list_ in as_delivered(ports_of(name, blocks, macros, constants)).items():
		if tag == NOT_WIRED:
			continue
		out = []
		for f in list_:
			choices = [(s["value"], strings.add(s["name"])) for s in f["settings"]]
			first = settings.add(choices) if choices else 0
			out.append((f["mask"], f["value"], strings.add(f["name"]), first, len(choices), f["kind"], f["player"], f["number"]))
		rows.append((strings.add(tag), fields.add(out), len(out)))
	return ports.add(rows), len(rows)


def quoted(text):
	return '"%s"' % text


def main():
	if len(sys.argv) != 2:
		sys.exit(__doc__)
	sets, regions, cabinets, cabinet_rows = [], Pool(), {}, []
	for board, files in DRIVERS:
		for path in files:
			text = without_comments(open("%s/%s" % (sys.argv[1], path), encoding="utf-8").read())
			macros = macros_of(text)
			constants = {m.group(1): m.group(2) for m in re.finditer(r"^#define[ \t]+(\w+)[ \t]+(0x[0-9a-fA-F]+|\d+)[ \t]*$", text, re.M)}
			# macros without arguments that stand for lists of macros, put in place
			plain = {m.group(1): m.group(2).replace("\\\n", "\n") for m in
				re.finditer(r"^[ \t]*#[ \t]*define[ \t]+(\w+)[ \t]+((?:[^\n]*\\\n)+[^\n]*)", text, re.M)}
			body = re.sub(r"^[ \t]*#(?:[^\n]*\\\n)*[^\n]*", "", text, flags=re.M)
			for _ in range(3):
				body = re.sub(r"\b(%s)\b" % "|".join(plain) if plain else r"(?!x)x", lambda m: plain[m.group(1)], body)
			for shared in SHARED_INPUTS:
				body += without_comments(open("%s/%s" % (sys.argv[1], shared), encoding="utf-8").read()) if "mahjong_matrix" in body else ""
			lists = {m.group(1): m.group(2) for m in re.finditer(r"ROM_START\s*\(\s*(\w+)\s*\)(.*?)\bROM_END\b", body, re.S)}
			blocks = {m.group(1): m.group(2) for m in re.finditer(r"INPUT_PORTS_START\s*\(\s*(\w+)\s*\)(.*?)\bINPUT_PORTS_END\b", body, re.S)}
			for m in re.finditer(r"^(GAMEL?|CONS)\(", body, re.M):
				a, _ = arguments(body, m.end())
				if m.group(1) != "CONS":
					year, name, parent, machine, inputs, _, init, turn, maker, title, flags = a[:11]
				else:
					year, name, parent, _, machine, inputs, _, init, maker, title, flags = a
					turn = "ROT0"
				if inputs not in cabinets:
					cabinets[inputs] = len(cabinet_rows)
					cabinet_rows.append(cabinet(inputs, blocks, macros, constants))
				rows, bioses, default = [], [], [None]
				for tag, size, fill, optional, list_ in memories(lists[name], macros, constants, bioses, default):
					rows.append((size, roms.add([tuple(r) for r in list_]), len(list_), tags.add(tag), fill, int(optional)))
				marks = [w for w, word in (("NOT_WORKING", "MACHINE_NOT_WORKING"), ("IMPERFECT", "MACHINE_IMPERFECT_GRAPHICS")) if word in flags]
				choice = next((n for n, b in bioses if b == default[0]), 0)
				sets.append(dict(name=name, bios=choice, maker=text_of(maker), machine=machine,
					init="" if init == "empty_init" else init.replace("init_", ""), first=regions.add(rows), regions=len(rows), parent=parent,
					year=int(re.sub(r"\D", "0", year)) if "?" not in year else 0, inputs=cabinets[inputs], board=board, turn=ROTATIONS[turn],
					flags="|".join("ARC_SET_" + w for w in marks) or "0"))
	index = {s["name"]: i for i, s in enumerate(sets)}

	print("// Made by tools/mksets.py from MAME %s's lists. Change the tool, not this." % MAME)
	print("\nconst char* const arcTags[] = {%s};" % ", ".join(map(quoted, tags.items)))
	print("\nconst struct ArcRom arcRoms[] = {")
	for check, name, offset, length, size, op, group, skip, flags, choice in roms.items:
		print("\t{0x%08x, 0x%08x, 0x%07x, 0x%07x, 0x%07x, ARC_ROM_%s, %d, %d, %s, %d}," % (check, name, offset, length, size, op, group, skip, flags, choice))
	print("};\n\nconst struct ArcRegion arcRegions[] = {")
	for row in regions.items:
		print("\t{0x%06x, %d, %d, %d, %d, %d}," % row)
	print("};\n\nconst char* const arcStrings[] = {\n\t%s\n};" % ",\n\t".join(map(quoted, strings.items)))
	print("\nconst struct ArcSetting arcSettings[] = {")
	for value, name in settings.items:
		print("\t{0x%02x, %d}," % (value, name))
	print("};\n\nconst struct ArcField arcFields[] = {")
	for mask, value, name, first, count, kind, player, number_ in fields.items:
		print("\t{0x%04x, 0x%04x, %d, %d, %d, ARC_FIELD_%s, %d, %d}," % (mask, value, name, first, count, kind, player, number_))
	print("};\n\nconst struct ArcPort arcPorts[] = {")
	for row in ports.items:
		print("\t{%d, %d, %d}," % row)
	print("};\n\nconst struct ArcInputList arcInputs[] = {")
	for row in cabinet_rows:
		print("\t{%d, %d}," % row)
	print("};\n\nconst struct ArcSet arcSets[] = {")
	for s in sets:
		print("\t{%s, %s, %s, %s, %d, %d, %d, %d, ARC_BOARD_%s, %d, %d, %s, %d}," % (quoted(s["name"]), quoted(s["maker"]),
			quoted(s["machine"]), quoted(s["init"]), s["first"], index.get(s["parent"], -1), s["year"], s["inputs"], s["board"], s["regions"],
			s["turn"], s["flags"], s["bios"]))
	print("};\n\nconst int arcSetCount = %d;" % len(sets))
	print("mksets: %d sets, %d memories, %d files, %d cabinets" % (len(sets), len(regions.items), len(roms.items), len(cabinet_rows)), file=sys.stderr)


main()

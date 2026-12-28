#!/usr/bin/env python3
# Copyright (c) 2026 Magnominus
#
# SPDX-License-Identifier: GPL-2.0-or-later
"""The descrambling of each Namco System 10 game, from MAME's source (BSD-3-Clause, by Andreas Naive, smf and windyfairy):
	tools/mkns10.py <MAME's source> > src/arcade/ns10keys.inc"""
import re
import sys

text = open(sys.argv[1] + "/src/mame/namco/namcos10.cpp", encoding="utf-8").read()
text = re.sub(r"//[^\n]*", "", text)
functions = {m[1]: m[2] for m in re.finditer(r"^void namcos10_mem\w+_state::ns10_(\w+)\(machine_config &config\)\n\{(.*?)^\}", text, re.M | re.S)}

HEAD = """/* Copyright (c) Andreas Naive, smf, windyfairy
 * Copyright (c) 2026 Magnominus
 *
 * SPDX-License-Identifier: GPL-2.0-or-later AND BSD-3-Clause
 * From MAME (src/mame/namco/namcos10.cpp, ns10crypt.cpp), BSD-3-Clause: see arqulators/LICENSES/BSD-3-Clause-MAME.txt.
 * The keys that MAME doesn't have (see OWN in the script) are arqPSX's own.
 * Written by tools/mkns10.py: don't edit it. */
"""


# Keys MAME doesn't have, found by arqPSX from the games' own data: a stretch of a game's program that other games of the same
# board share gives words of plaintext beside its ciphertext, and every word's mask is linear in the three words before it but
# for one product, so enough of them pin the key down (to one of the equivalent keys, which all decrypt alike).
OWN = {
	"slotouji": (0x3583, "uint64_t m = c ^ p; return ((m >> 8) & (m >> 10) & 1) << 4;", [
		0x313A3C8BA980, 0xE7DD72E55160, 0xE7DD7C792969, 0xAAA010859080,
		0x884D17CF1420, 0xAB4CFB66500A, 0x9DB80FBCD121, 0xE7DD72E5F1A1,
		0x5992B93B4879, 0xA0C12B3F6004, 0xFE9D19B491C1, 0x5E5C3367B4A1,
		0x205, 0xAB4C5BA75050, 0x4C91871F5003, 0x12CD14B9E861,
		0x98E181D1A9A0, 0xE14879105161, 0xE14878C02961, 0x2829780180A0,
		0x28C851C11C30, 0xA849F8615008, 0x19E800C0D1A0, 0xE1487910D1A1,
		0x508EA8B04869, 0x80C028716000, 0xF90E3100D1C1, 0x79CE9911B0A9,
		0x1, 0xA84978A15010, 0x490180A15101, 0x30CF9970E061,
	]),
	"gegemdb": (0x2D46, "uint64_t m = c ^ p; return ((m >> 3) & (odd(c & 0xB048A913) ^ odd(p & 0x240CA913)) & 1) << 9;", [
		0x2BB6BA0191CE, 0x282AA6AB91FE, 0x54C018C28930, 0x68180A917D1F,
		0x3773F2B38411, 0x377334448980, 0x201DDFB80006, 0xB51C3CEFFC11,
		0x7F7658ECFD13, 0x92373F1B880B, 0x282A27587C4C, 0xC6F70D918000,
		0x7CEA9942A8EE, 0x282AF26B68E0, 0x5BC1F46667B1, 0x9A00BDD91A20,
		0xF44C6E6791FE, 0x7C4491FC91FE, 0x87DC8FBA8931, 0x7420964C7D7F,
		0xEB3307039C11, 0xEB331E448A80, 0xEC83E9B90000, 0xF1746F5E9C11,
		0x73900B66FD13, 0x9E9BB37B8808, 0x7C4403B37DCC, 0x194716910000,
		0xFB9871A968EE, 0x7C44162068EC, 0x947784DC61B1, 0x0E5CFF991620,
	], [
		# each restart's first state, found from blocks of fill bytes (and one of code); any of the equivalent values decrypts alike
		0x02CF001F, 0x02CF0087, 0x024100CE, 0x00C7005E, 0x000E0055, 0x02410056, 0x0080001C, 0x000E00CD,
		0x0049008F, 0x00800084, 0x00490017, 0x0288005D, 0x00C700C6, 0x028800C5, 0x0206008C, 0x02060014,
	]),
	"kd2001": (0x2A, "uint64_t m = c ^ p; return ((m >> 12) & (odd(c & 0xEDF0D9AE02F2) ^ odd(p & 0x04491C8602F2)) & 1) << 2;", [
		0xAFF1D6166570, 0xBD043C802613, 0x121EE302582, 0xE2904311A3F9,
		0x72681DE967F8, 0x6CE5A6459A69, 0x2CE98B46AED2, 0x4F74E42871A1,
		0x1F98B2A22F60, 0xB27C057BF901, 0x6DF03D13D678, 0x20FA26827A86,
		0x3F09250A84F0, 0xDD8E9034502, 0x400C52B3DD69, 0x524C168A97F1,
		0x460EAB26E170, 0x113E98882613, 0xA96F57302792, 0xC388E95FA3FD,
		0x68E4ED67F8, 0x504C238E9A69, 0x26E25B99EED2, 0x9056D9FAF1A1,
		0xA418DA682760, 0xF7C6A82DF809, 0xA470ED45C678, 0xF97A8E567A02,
		0x85EEF54A84F0, 0xF6D8F9176402, 0x76AE8EA7DD79, 0x246E09C097B3,
	], [
		# the game starts its cipher only once, at restart 0; its first state comes from the header every program begins with
		0x02390315, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	]),
}


# Input boards MAME leaves out: kd2001 talks to its pad's motor board over JVS through the EXIO board's processor
IO = {"kd2001": "exio"}


def c_code(body):
	body = body.replace("previous_cipherwords", "c").replace("previous_plainwords", "p").replace("previous_masks", "m")
	body = re.sub(r"\b(uint64_t|u64)\b", "uint64_t", body).replace("gf2_reduce", "odd").replace("constexpr", "static const")
	body = re.sub(r"values\[16\]\s*\{", "values[16] = {", body)
	return re.sub(r"\s+", " ", body).strip()


print(HEAD)
rows = []
for name, body in functions.items():
	order = re.search(r"m_unscrambler = .*?bitswap<16>\(data,([^)]*)\)", body)
	if not order:
		continue
	order = [int(x, 0) for x in order[1].split(",")]
	assert sorted(order) == list(range(16)), name
	chips = re.search(r"namcos10_nand_(\w+)\(config, (\d+)\)", body)
	io = re.search(r"namcos10_(exio|mgexio|exfinalio)\(config\)", body)
	if name in IO:
		io = (None, IO[name])
	masks = [int(x, 16) for x in re.findall(r"\b0x([0-9a-f]{16})ULL", body.split("[] (uint", 2)[1] if "DECRYPTER" in body else "")]
	kind, constant, formula, start = "PLAIN", 0, "NULL", "NULL"
	if "NONLINEAR" in body:
		kind = "TABLE"
	elif "TYPE2" in body:
		kind = "FORMULA"
	if kind == "PLAIN" and name in OWN:
		constant, what, masks = OWN[name][:3]
		kind, formula = "FORMULA", name + "Bits"
		print("static uint16_t %s(uint64_t c, uint64_t p) { %s }" % (formula, what))
		if len(OWN[name]) > 3:
			start = name + "Start"
			print("static uint64_t %s(int iv) { static const uint64_t values[16] = { %s }; return values[iv]; }" % (start, ", ".join("0x%X" % v for v in OWN[name][3])))
	elif kind != "PLAIN":
		assert len(masks) >= 32, (name, len(masks))
		masks = masks[:32]
		constant = int(re.search(r"\},\s*(0x[0-9a-f]{4}),\s*\[\]", body)[1], 16)
	if kind == "FORMULA" and name not in OWN:
		what = re.search(r"-> uint16_t \{(.*?)\n\t\t\}", body, re.S)[1]
		formula = name + "Bits"
		what = c_code(what)
		unused = "".join("(void) %s; " % v for v in "cp" if not re.search(r"\b%s\b" % v, what))
		print("static uint16_t %s(uint64_t c, uint64_t p) { %s%s }" % (formula, unused, what))
	if kind == "TABLE":
		constant |= int(re.search(r"return nonlinear_bit << (\d+)", body)[1]) << 16
	given = re.search(r"\(int iv\) -> uint64_t \{(.*?)\n\t\t\}", body, re.S)
	if given:
		start = name + "Start"
		print("static uint64_t %s(int iv) { %s }" % (start, c_code(given[1])))
	rows.append((name, order, chips, io, kind, constant, masks, formula, start))
print("\nstatic const struct Key keys[] = {")
for name, order, chips, io, kind, constant, masks, formula, start in rows:
	print('\t{ "ns10_%s", KEY_%s, %s, %s, %s, 0x%X, %s, %s,' % (name, kind, chips[2] if chips else 0, "true" if chips and chips[1] != "k9f2808u0b" else "false",
		{None: "NS10_NO_IO", "exio": "NS10_EXIO", "mgexio": "NS10_MGEXIO", "exfinalio": "NS10_EXFINAL"}[io and io[1]], constant, formula, start))
	print("\t\t{ %s }," % ", ".join(map(str, order)))
	for half in (masks[:16], masks[16:]) if masks else ((0,), (0,)):
		print("\t\t{ %s }," % ", ".join("0x%X" % m for m in half))
	print("\t},")
print("};")
